#include "bounded_open.h"

#include <wil/resource.h>
#include <windows.h>
// winternl.h needs windows.h first.
#include <winternl.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "nt/ntdll.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "replace_tries.h"

namespace qi::native::detail {
namespace {

constexpr ULONG kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr std::size_t kMostNameBytes = std::numeric_limits<USHORT>::max() - sizeof(wchar_t);

[[nodiscard]] std::uint32_t Win32Of(NTSTATUS status) noexcept {
  const nt::RtlNtStatusToDosErrorFn convert = nt::Ntdll().status_to_win32;
  return convert == nullptr ? DWORD{ERROR_MR_MID_NOT_FOUND} : convert(status);
}

// NtCreateFile of `name`, tried while an opportunistic lock is in the way.
[[nodiscard]] Result<wil::unique_hfile> OpenName(OBJECT_ATTRIBUTES& attributes,
                                                 const std::wstring& path,
                                                 const FileOpening& opening) {
  const nt::NtCreateFileFn create = nt::Ntdll().create_file;
  if (create == nullptr) {
    return std::unexpected(Error::Win32(ERROR_PROC_NOT_FOUND, L"ntdll.dll!NtCreateFile"));
  }
  const int tries = opening.wait_for_oplock ? kReplaceTries : 1;
  for (int tried = 1;; ++tried) {
    IO_STATUS_BLOCK io{};
    HANDLE opened = nullptr;
    const NTSTATUS status = create(
        &opened, opening.access | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &attributes, &io, nullptr,
        FILE_ATTRIBUTE_NORMAL, opening.share, opening.disposition,
        opening.options | nt::kFileSynchronousIoNonalert | nt::kFileCompleteIfOplocked, nullptr, 0);
    wil::unique_hfile handle(NT_SUCCESS(status) ? opened : nullptr);
    const std::uint32_t error = NT_SUCCESS(status) ? DWORD{ERROR_SUCCESS} : Win32Of(status);
    // The first is a success whose handle waits for the holder at its next call: closed again.
    const bool locked =
        status == nt::kStatusOplockBreakInProgress ||
        (error == ERROR_SHARING_VIOLATION && io.Information == nt::kFileOpbatchBreakUnderway);
    if (!locked) {
      if (NT_SUCCESS(status)) {
        return handle;
      }
      return std::unexpected(
          Error::Win32(error == ERROR_ALREADY_EXISTS ? std::uint32_t{ERROR_FILE_EXISTS} : error,
                       std::format(L"NtCreateFile({})", path)));
    }
    handle.reset();
    if (tried == tries) {
      return std::unexpected(
          Error::Win32(ERROR_SHARING_VIOLATION,
                       std::format(L"NtCreateFile({}): another program locks it", path)));
    }
    PauseBetweenTries();
  }
}

[[nodiscard]] UNICODE_STRING UnicodeOf(std::wstring& text) noexcept {
  const auto bytes = static_cast<USHORT>(text.size() * sizeof(wchar_t));
  return {.Length = bytes, .MaximumLength = bytes, .Buffer = text.data()};
}

[[nodiscard]] Error NameError(const std::wstring& path) {
  return Error::Win32(ERROR_INVALID_NAME, std::format(L"{}: not a plain name", path));
}

}  // namespace

bool IsPlainName(std::wstring_view name) noexcept {
  return !name.empty() && name != L"." && name != L".." &&
         name.size() * sizeof(wchar_t) <= kMostNameBytes &&
         name.find_first_of(L"\\/:") == std::wstring_view::npos;
}

Result<wil::unique_hfile> OpenRelative(HANDLE folder, std::wstring_view name,
                                       const std::wstring& path, const FileOpening& opening) {
  if (!IsPlainName(name)) {
    return std::unexpected(NameError(path));
  }
  std::wstring text(name);
  UNICODE_STRING unicode = UnicodeOf(text);
  OBJECT_ATTRIBUTES attributes{};
  InitializeObjectAttributes(&attributes, &unicode, OBJ_CASE_INSENSITIVE | nt::kObjDontReparse,
                             folder, opening.security);
  FileOpening named = opening;
  named.options |= nt::kFileOpenReparsePoint;
  Result<wil::unique_hfile> opened = OpenName(attributes, path, named);
  if (!opened && opened.error().code() == ERROR_PATH_NOT_FOUND) {
    return std::unexpected(Error::Win32(ERROR_FILE_NOT_FOUND, opened.error().operation()));
  }
  return opened;
}

Result<wil::unique_hfile> OpenAgain(HANDLE folder, const std::wstring& path,
                                    const FileOpening& opening) {
  UNICODE_STRING none{};  // No name below `folder`: the folder itself.
  OBJECT_ATTRIBUTES attributes{};
  InitializeObjectAttributes(&attributes, &none, nt::kObjDontReparse, folder, nullptr);
  return OpenName(attributes, path, opening);
}

Result<wil::unique_hfile> OpenByPath(const std::wstring& path, const FileOpening& opening) {
  const Result<std::wstring> full = FullPathOf(path);
  if (!full) {
    return std::unexpected(full.error());
  }
  std::wstring text = NtPathOf(*full);
  if (text.size() * sizeof(wchar_t) > kMostNameBytes) {
    return std::unexpected(NameError(path));
  }
  UNICODE_STRING unicode = UnicodeOf(text);
  SECURITY_QUALITY_OF_SERVICE identify{.Length = sizeof(SECURITY_QUALITY_OF_SERVICE),
                                       .ImpersonationLevel = SecurityIdentification,
                                       .ContextTrackingMode = SECURITY_STATIC_TRACKING,
                                       .EffectiveOnly = TRUE};
  OBJECT_ATTRIBUTES attributes{};
  InitializeObjectAttributes(&attributes, &unicode, OBJ_CASE_INSENSITIVE, nullptr,
                             opening.security);
  attributes.SecurityQualityOfService = &identify;
  return OpenName(attributes, path, opening);
}

std::wstring NtPathOf(std::wstring_view full_path) {
  constexpr std::wstring_view kNtPrefix = LR"(\??\)";
  constexpr std::wstring_view kUnc = LR"(\??\UNC\)";
  constexpr std::size_t kServer = 2;
  constexpr std::size_t kDevicePrefix = 4;
  if (full_path.starts_with(LR"(\\?\)") || full_path.starts_with(LR"(\\.\)")) {
    return std::wstring(kNtPrefix).append(full_path.substr(kDevicePrefix));
  }
  if (full_path.starts_with(LR"(\\)")) {
    return std::wstring(kUnc).append(full_path.substr(kServer));
  }
  return std::wstring(kNtPrefix).append(full_path);
}

Result<std::wstring> FullPathOf(const std::wstring& path) {
  constexpr std::size_t kFirstSize = 260;
  std::wstring full(kFirstSize, L'\0');
  for (;;) {
    const DWORD length =
        GetFullPathNameW(path.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
    if (length == 0) {
      const DWORD error = GetLastError();
      return std::unexpected(Error::Win32(error, std::format(L"GetFullPathNameW({})", path)));
    }
    const bool fits = length < full.size();
    full.resize(length);
    if (fits) {
      return full;
    }
  }
}

// SetFileInformationByHandle(FileRenameInfo) turns a relative name into a full DOS path before it
// calls the kernel, and a full path beside a RootDirectory is ERROR_INVALID_PARAMETER: the rename
// goes to NtSetInformationFile, which takes a plain name in the file's folder or below
// RootDirectory.
NTSTATUS SetName(const Renaming& renaming) {
  const std::wstring_view name = renaming.name;
  constexpr auto kStatusProcedureNotFound = std::bit_cast<NTSTATUS>(0xC000007AU);
  constexpr auto kStatusObjectNameInvalid = std::bit_cast<NTSTATUS>(0xC0000033U);
  const nt::NtSetInformationFileFn set = nt::Ntdll().set_information_file;
  if (set == nullptr) {
    return kStatusProcedureNotFound;
  }
  if (!IsPlainName(name)) {
    return kStatusObjectNameInvalid;
  }
  const std::size_t name_bytes = name.size() * sizeof(wchar_t);
  // FILE_RENAME_INFO has FILE_RENAME_INFORMATION's layout and ends in the first character of the
  // name; operator new aligns the buffer.
  std::vector<std::byte> buffer(sizeof(FILE_RENAME_INFO) + name_bytes);
  auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
  // ReplaceIfExists, the first member, shares a union with Flags: written as bytes.
  const BOOLEAN over = renaming.replace ? TRUE : FALSE;
  std::memcpy(buffer.data(), &over, sizeof(over));
  info->RootDirectory = renaming.folder;
  info->FileNameLength = static_cast<DWORD>(name_bytes);
  std::memcpy(&buffer.at(offsetof(FILE_RENAME_INFO, FileName)), name.data(), name_bytes);
  IO_STATUS_BLOCK io{};
  return set(renaming.file, &io, info, static_cast<ULONG>(buffer.size()),
             nt::kFileRenameInformation);
}

std::uint32_t RenameWithin(const Renaming& renaming) {
  bool replaceable = false;  // The target opened with DELETE access, and is a writable file.
  if (renaming.replace) {
    const Result<wil::unique_hfile> target =
        OpenRelative(renaming.folder, renaming.name, std::wstring(renaming.name),
                     {.access = DELETE, .wait_for_oplock = false});
    if (!target && target.error().code() == ERROR_SHARING_VIOLATION) {
      return renaming.in_use;
    }
    FILE_BASIC_INFO info{};
    replaceable =
        target &&
        GetFileInformationByHandleEx(target->get(), FileBasicInfo, &info, sizeof(info)) != 0 &&
        (info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY)) == 0;
    // Closed here. Any other failure is the rename's to tell.
  }
  const NTSTATUS status =
      SetName({.file = renaming.file, .name = renaming.name, .replace = renaming.replace});
  const std::uint32_t error = NT_SUCCESS(status) ? DWORD{ERROR_SUCCESS} : Win32Of(status);
  // Nothing about the target itself refuses the rename. Another program can have it open for its
  // attributes alone, which no share check sees, or mapped as an image.
  return error == ERROR_ACCESS_DENIED && replaceable ? renaming.in_use : error;
}

Result<void> DeleteByHandle(HANDLE file, const std::wstring& path) {
  FILE_DISPOSITION_INFO disposition{.DeleteFile = TRUE};
  if (SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition)) ==
      0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"delete {}", path)));
  }
  return {};
}

Result<void> RemoveRelative(HANDLE folder, std::wstring_view name, const std::wstring& path) {
  const Result<wil::unique_hfile> file = OpenRelative(folder, name, path,
                                                      {.access = DELETE,
                                                       .share = kShareAll,
                                                       .options = nt::kFileNonDirectoryFile,
                                                       .wait_for_oplock = false});
  if (!file) {
    return std::unexpected(file.error());
  }
  return DeleteByHandle(file->get(), path);
}

std::wstring JoinPath(std::wstring_view folder, std::wstring_view name) {
  return folder.ends_with(L'\\') ? std::format(L"{}{}", folder, name)
                                 : std::format(L"{}\\{}", folder, name);
}

}  // namespace qi::native::detail
