#include "qi/native/devices.h"

#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "file_handles.h"
#include "qi/native/processes.h"

namespace qi::native {
namespace {

constexpr DWORD kFirstTargetChars = 512;
constexpr DWORD kMaxTargetChars = 32768;

[[nodiscard]] Error LastError(std::wstring operation) {
  const DWORD error = GetLastError();
  return Error::Win32(error, std::move(operation));
}

// The first target of `device` ("C:"); nullopt when the letter has none.
[[nodiscard]] std::optional<std::wstring> FirstTarget(const wchar_t* device) {
  std::vector<wchar_t> buffer(kFirstTargetChars);
  for (;;) {
    const DWORD written = QueryDosDeviceW(device, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (written != 0) {
      // A multi-string: the first target ends at the first NUL.
      return std::wstring(buffer.data(), wcsnlen(buffer.data(), written));
    }
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || buffer.size() >= kMaxTargetChars) {
      return std::nullopt;
    }
    buffer.assign(buffer.size() * 2, L'\0');
  }
}

}  // namespace

std::vector<DriveDevice> QueryDriveDevices() {
  std::vector<DriveDevice> drives;
  for (wchar_t letter = L'A'; letter <= L'Z'; ++letter) {
    const std::wstring device{letter, L':'};
    std::optional<std::wstring> target = FirstTarget(device.c_str());
    if (target && !target->empty()) {
      drives.push_back(DriveDevice{.letter = letter, .target = std::move(*target)});
    }
  }
  return drives;
}

std::vector<VolumeDevice> QueryVolumeDevices() {
  using unique_hfind_volume =
      wil::unique_any_handle_invalid<decltype(&::FindVolumeClose), ::FindVolumeClose>;
  std::vector<VolumeDevice> volumes;
  constexpr DWORD kNameChars = MAX_PATH + 1;  // "\\?\Volume{guid}\" is 49 characters.
  std::wstring name(kNameChars, L'\0');
  unique_hfind_volume find(FindFirstVolumeW(name.data(), kNameChars));
  if (!find) {
    return volumes;
  }
  for (bool more = true; more;
       more = FindNextVolumeW(find.get(), name.data(), kNameChars) != FALSE) {
    const std::wstring root(name.c_str());  // "\\?\Volume{guid}\".
    // QueryDosDeviceW takes the name without the \\?\ prefix and the last backslash.
    constexpr std::size_t kPrefix = 4;
    if (root.size() > kPrefix + 1 && root.ends_with(L'\\')) {
      const std::wstring dos = root.substr(kPrefix, root.size() - kPrefix - 1);
      if (std::optional<std::wstring> device = FirstTarget(dos.c_str());
          device && !device->empty()) {
        // The type of the device itself: the GUID name resolves through this session's names first,
        // which another process of the session can redefine between the two calls.
        const std::wstring device_root = std::wstring(LR"(\\?\GLOBALROOT)") + *device + L'\\';
        volumes.push_back(
            {.device = std::move(*device), .drive_type = GetDriveTypeW(device_root.c_str())});
      }
    }
  }
  return volumes;
}

Result<std::wstring> WindowsDirectory() {
  const UINT needed = GetWindowsDirectoryW(nullptr, 0);
  if (needed == 0) {
    return std::unexpected(LastError(L"GetWindowsDirectoryW"));
  }
  std::wstring path(needed, L'\0');
  const UINT written = GetWindowsDirectoryW(path.data(), needed);
  if (written == 0 || written >= needed) {
    return std::unexpected(LastError(L"GetWindowsDirectoryW"));
  }
  path.resize(written);
  return path;
}

Result<std::wstring> CurrentUserSidText() {
  Result<UserSid> user = ProcessHandle::Current().User();
  if (!user) {
    return std::unexpected(user.error());
  }
  return std::move(user->text);
}

Result<FileIdentityFields> QueryFileIdentity(const std::wstring& path) {
  const wil::unique_hfile file(CreateFileW(
      path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | kIdentifyOnly, nullptr));
  if (!file) {
    return std::unexpected(LastError(std::format(L"CreateFileW({})", path)));
  }
  return IdentityOfHandle(file.get());
}

const IdentityReads& WindowsIdentityReads() noexcept {
  static constexpr IdentityReads kReads{
      .file_id =
          [](HANDLE file, FILE_ID_INFO* id) {
            return GetFileInformationByHandleEx(file, FileIdInfo, id, sizeof(*id));
          },
      .file_system =
          [](HANDLE file, wchar_t* name, DWORD chars) {
            return GetVolumeInformationByHandleW(file, nullptr, 0, nullptr, nullptr, nullptr, name,
                                                 chars);
          },
      .by_handle =
          [](HANDLE file, BY_HANDLE_FILE_INFORMATION* info) {
            return GetFileInformationByHandle(file, info);
          }};
  return kReads;
}

Result<bool> EntryPlaceIdsOf(HANDLE file, ReadFileSystem read_name) {
  constexpr DWORD kNameChars = MAX_PATH + 1;  // The most GetVolumeInformationByHandleW writes.
  std::wstring name(kNameChars, L'\0');
  if (read_name(file, name.data(), kNameChars) == FALSE) {
    return std::unexpected(LastError(L"GetVolumeInformationByHandleW"));
  }
  name.resize(name.find(L'\0'));
  return name == L"FAT" || name == L"FAT32" || name == L"exFAT";
}

Result<FileIdentityFields> IdentityOfHandle(HANDLE file) {
  return IdentityOfHandle(file, WindowsIdentityReads());
}

Result<FileIdentityFields> IdentityOfHandle(HANDLE file, const IdentityReads& reads) {
  FileIdentityFields info{};
  FILE_ID_INFO id{};
  if (reads.file_id(file, &id) != FALSE) {
    info.volume_serial = id.VolumeSerialNumber;
    static_assert(sizeof(id.FileId.Identifier) == sizeof(info.file_id));
    std::memcpy(info.file_id.data(), static_cast<const void*>(id.FileId.Identifier),
                info.file_id.size());
  } else {
    const DWORD error = GetLastError();
    const Error unread = Error::Win32(error, L"GetFileInformationByHandleEx(FileIdInfo)");
    if (error != ERROR_INVALID_PARAMETER) {
      return std::unexpected(unread);
    }
    // FAT32 has no FileIdInfo (Observed on 26100). Another volume failing it, such as a share
    // whose server lacks it, has no file index known to be unique.
    const Result<bool> entry_place = EntryPlaceIdsOf(file, reads.file_system);
    if (!entry_place) {
      return std::unexpected(entry_place.error());
    }
    if (!*entry_place) {
      return std::unexpected(unread);
    }
    BY_HANDLE_FILE_INFORMATION by_handle{};
    if (reads.by_handle(file, &by_handle) == FALSE) {
      return std::unexpected(LastError(L"GetFileInformationByHandle"));
    }
    info.volume_serial = by_handle.dwVolumeSerialNumber;
    const std::uint64_t index =
        (std::uint64_t{by_handle.nFileIndexHigh} << 32U) | by_handle.nFileIndexLow;
    std::memcpy(info.file_id.data(), &index, sizeof(index));
  }
  FILE_BASIC_INFO basic{};
  if (GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic)) == FALSE) {
    return std::unexpected(LastError(L"GetFileInformationByHandleEx(FileBasicInfo)"));
  }
  FILE_STANDARD_INFO standard{};
  if (GetFileInformationByHandleEx(file, FileStandardInfo, &standard, sizeof(standard)) == FALSE) {
    return std::unexpected(LastError(L"GetFileInformationByHandleEx(FileStandardInfo)"));
  }
  info.last_write = static_cast<std::uint64_t>(basic.LastWriteTime.QuadPart);
  info.change_time = static_cast<std::uint64_t>(basic.ChangeTime.QuadPart);
  info.size = static_cast<std::uint64_t>(standard.EndOfFile.QuadPart);
  return info;
}

}  // namespace qi::native
