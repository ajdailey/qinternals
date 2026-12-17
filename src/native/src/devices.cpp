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
      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  if (!file) {
    return std::unexpected(LastError(std::format(L"CreateFileW({})", path)));
  }
  return IdentityOfHandle(file.get());
}

Result<FileIdentityFields> IdentityOfHandle(HANDLE file) {
  FILE_ID_INFO id{};
  if (GetFileInformationByHandleEx(file, FileIdInfo, &id, sizeof(id)) == FALSE) {
    return std::unexpected(LastError(L"GetFileInformationByHandleEx(FileIdInfo)"));
  }
  FILE_BASIC_INFO basic{};
  if (GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic)) == FALSE) {
    return std::unexpected(LastError(L"GetFileInformationByHandleEx(FileBasicInfo)"));
  }
  FILE_STANDARD_INFO standard{};
  if (GetFileInformationByHandleEx(file, FileStandardInfo, &standard, sizeof(standard)) == FALSE) {
    return std::unexpected(LastError(L"GetFileInformationByHandleEx(FileStandardInfo)"));
  }
  FileIdentityFields info{.volume_serial = id.VolumeSerialNumber,
                          .file_id = {},
                          .last_write = static_cast<std::uint64_t>(basic.LastWriteTime.QuadPart),
                          .change_time = static_cast<std::uint64_t>(basic.ChangeTime.QuadPart),
                          .size = static_cast<std::uint64_t>(standard.EndOfFile.QuadPart)};
  static_assert(sizeof(id.FileId.Identifier) == sizeof(info.file_id));
  std::memcpy(info.file_id.data(), static_cast<const void*>(id.FileId.Identifier),
              info.file_id.size());
  return info;
}

}  // namespace qi::native
