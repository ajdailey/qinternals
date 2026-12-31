#include "image_origin.h"

#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include "bounded_open.h"
#include "file_handles.h"
#include "final_path.h"
#include "folder_security.h"
#include "nt/ntdll.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/folders.h"
#include "qi/native/system_info.h"

namespace qi::native {
namespace {

[[nodiscard]] bool IsMissing(std::uint32_t code) noexcept {
  return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
}

// The Windows folder of the computer: GetWindowsDirectoryW can give one of the user's own on a
// terminal server.
[[nodiscard]] Result<std::wstring> WindowsFolder() {
  std::wstring folder(GetSystemWindowsDirectoryW(nullptr, 0), L'\0');
  const UINT written = GetSystemWindowsDirectoryW(folder.data(), static_cast<UINT>(folder.size()));
  if (written == 0 || written >= folder.size()) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"GetSystemWindowsDirectoryW"));
  }
  folder.resize(written);
  return folder;
}

// The folder in the value `name` that Windows Setup writes; empty when there is no such value.
[[nodiscard]] Result<std::wstring> ProgramsFolder(const wchar_t* name) {
  constexpr const wchar_t* kKey = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion";
  DWORD size = 0;
  LSTATUS status =
      RegGetValueW(HKEY_LOCAL_MACHINE, kKey, name, RRF_RT_REG_SZ, nullptr, nullptr, &size);
  std::wstring folder(size / sizeof(wchar_t), L'\0');
  if (status == ERROR_SUCCESS) {
    status =
        RegGetValueW(HKEY_LOCAL_MACHINE, kKey, name, RRF_RT_REG_SZ, nullptr, folder.data(), &size);
  }
  if (status == ERROR_FILE_NOT_FOUND) {
    return std::wstring();
  }
  if (status != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(static_cast<DWORD>(status), std::format(L"RegGetValueW({})", name)));
  }
  folder.resize(std::min(folder.find(L'\0'), folder.size()));
  return folder;
}

// Whether the file is below one of `folders`; an error when its path does not tell and it is on the
// volume of one.
[[nodiscard]] Result<bool> IsBelow(HANDLE file, const Result<std::wstring>& path,
                                   std::span<const SystemFolder> folders) {
  std::vector<std::uint64_t> unclear;  // The volumes of the folders it could be below.
  for (const SystemFolder& folder : folders) {
    const std::optional<bool> below = path ? PathIsAtOrUnder(*path, folder.path) : std::nullopt;
    if (below.value_or(false)) {
      return true;
    }
    if (!below) {
      unclear.push_back(folder.volume_serial);
    }
  }
  if (unclear.empty()) {
    return false;
  }
  const Result<FileIdentityFields> identity = IdentityOfHandle(file);
  if (!identity) {
    return std::unexpected(identity.error());
  }
  if (!std::ranges::contains(unclear, identity->volume_serial)) {
    return false;
  }
  return std::unexpected(
      path ? Error::Win32(ERROR_BAD_PATHNAME, std::format(L"{}: no drive letter", *path))
           : path.error());
}

// The answer for a system's file whose folder gives `error`. Denied access comes from the folder's
// own access list, not from how other programs have it open. A folder whose list another account
// can change is not the system's either way.
[[nodiscard]] Result<std::optional<SystemFile>> NotIfDenied(const Error& error) {
  if (error.code() == ERROR_ACCESS_DENIED) {
    return std::nullopt;
  }
  return std::unexpected(error);
}

}  // namespace

Result<std::optional<SystemFolder>> SystemFolderAt(const std::wstring& path) {
  // Neither read, write nor delete access, which another program's share mode could refuse.
  const Result<wil::unique_hfile> folder =
      detail::OpenByPath(path, {.access = FILE_READ_ATTRIBUTES,
                                .share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                .options = nt::kFileDirectoryFile | nt::kFileOpenForBackupIntent});
  if (!folder) {
    if (IsMissing(folder.error().code())) {
      return std::nullopt;
    }
    return std::unexpected(folder.error());
  }
  Result<std::wstring> final_path = FinalPathOf(folder->get(), path);
  if (!final_path) {
    return std::unexpected(final_path.error());
  }
  const Result<FileIdentityFields> identity = IdentityOfHandle(folder->get());
  if (!identity) {
    return std::unexpected(identity.error());
  }
  return SystemFolder{.path = *std::move(final_path), .volume_serial = identity->volume_serial};
}

Result<std::vector<SystemFolder>> SystemFolders() {
  std::array named{WindowsFolder(), ProgramsFolder(L"ProgramFilesDir"),
                   ProgramsFolder(L"ProgramFilesDir (x86)")};
  std::vector<SystemFolder> folders;
  folders.reserve(named.size());
  for (const Result<std::wstring>& name : named) {
    if (!name) {
      return std::unexpected(name.error());
    }
    if (name->empty()) {
      continue;
    }
    Result<std::optional<SystemFolder>> folder = SystemFolderAt(*name);
    if (!folder) {
      return std::unexpected(folder.error());
    }
    if (folder->has_value()) {
      folders.push_back(**std::move(folder));
    } else if (folders.empty()) {  // The Windows folder, the first, is never missing.
      return std::unexpected(Error::Win32(ERROR_PATH_NOT_FOUND, *name));
    }
  }
  return folders;
}

Result<std::optional<SystemFile>> AsSystemFile(HANDLE file, const std::wstring& name,
                                               std::span<const SystemFolder> folders) {
  Result<std::wstring> path = FinalPathOf(file, name);
  const Result<bool> systems = IsBelow(file, path, folders).and_then([&](bool below) {
    return below ? detail::OwnedBySystem(file, name) : Result<bool>(false);
  });
  if (!systems) {
    return std::unexpected(systems.error());
  }
  if (!*systems) {
    return std::nullopt;
  }
  // Held before it is checked: from then on no link or other folder takes its place. The hold takes
  // a read access, which a program that shares the folder with nobody refuses.
  Result<HeldDirectory> folder = HeldDirectory::Open(FolderOf(*path), FinalPath::kMustMatch);
  if (!folder) {
    return NotIfDenied(folder.error());
  }
  const Result<bool> closed =
      detail::OpenAgain(detail::HeldDirectoryAccess::HandleOf(*folder), folder->path(),
                        {.access = READ_CONTROL,
                         .share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         .options = nt::kFileDirectoryFile | nt::kFileOpenForBackupIntent})
          .and_then([&folder](const wil::unique_hfile& readable) {
            return detail::IsSystemFolder(readable.get(), folder->path());
          });
  if (!closed) {
    return NotIfDenied(closed.error());
  }
  if (!*closed) {
    return std::nullopt;
  }
  return SystemFile{.path = *std::move(path), .folder = *std::move(folder)};
}

}  // namespace qi::native
