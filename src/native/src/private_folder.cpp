#include "qi/native/private_folder.h"

#include <wil/resource.h>
#include <windows.h>
// winternl.h needs windows.h first.
#include <winternl.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "file_handles.h"
#include "folder_security.h"
#include "nt/ntdll.h"
#include "qi/native/folders.h"
#include "qi/native/system_info.h"

namespace qi::native {
namespace {

using detail::CheckNoOtherWriter;
using detail::CheckOwner;
using detail::OwnerOnlyDescriptor;
using detail::ProcessUser;

// Read and write sharing, no delete, as HeldDirectory holds a folder.
constexpr ULONG kFolderShare = FILE_SHARE_READ | FILE_SHARE_WRITE;
constexpr ACCESS_MASK kFolderAccess =
    FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | READ_CONTROL | SYNCHRONIZE;
constexpr ACCESS_MASK kNewFileAccess =
    FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | DELETE | SYNCHRONIZE;
constexpr ACCESS_MASK kReadFileAccess =
    FILE_READ_DATA | FILE_READ_ATTRIBUTES | READ_CONTROL | SYNCHRONIZE;
constexpr ACCESS_MASK kDeleteAccess = DELETE | FILE_READ_ATTRIBUTES | SYNCHRONIZE;
constexpr ULONG kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

[[nodiscard]] Error LastError(const std::wstring& operation) {
  const DWORD error = GetLastError();
  return Error::Win32(error, operation);
}

[[nodiscard]] std::wstring Joined(std::wstring_view folder, std::wstring_view name) {
  return folder.ends_with(L'\\') ? std::format(L"{}{}", folder, name)
                                 : std::format(L"{}\\{}", folder, name);
}

struct Opening {
  ACCESS_MASK access = 0;
  ULONG share = 0;
  ULONG disposition = 0;
  ULONG options = 0;
  SECURITY_DESCRIPTOR* security = nullptr;
};

// NtCreateFile of `name` relative to `root`, never following a reparse point. A missing name is
// ERROR_FILE_NOT_FOUND and a taken one ERROR_FILE_EXISTS, so callers compare Win32 codes.
[[nodiscard]] Result<wil::unique_hfile> OpenRelative(HANDLE root, std::wstring_view name,
                                                     const std::wstring& path,
                                                     const Opening& opening) {
  const nt::NtCreateFileFn create = nt::Ntdll().create_file;
  if (create == nullptr) {
    return std::unexpected(Error::Win32(ERROR_PROC_NOT_FOUND, L"ntdll.dll!NtCreateFile"));
  }
  constexpr std::size_t kMaxName = std::numeric_limits<USHORT>::max() / sizeof(wchar_t);
  if (name.empty() || name == L"." || name == L".." || name.size() > kMaxName ||
      name.find_first_of(L"\\/") != std::wstring::npos) {
    return std::unexpected(
        Error::Win32(ERROR_INVALID_NAME, std::format(L"{}: not a plain name", path)));
  }
  std::wstring text(name);
  UNICODE_STRING unicode{.Length = static_cast<USHORT>(text.size() * sizeof(wchar_t)),
                         .MaximumLength = static_cast<USHORT>(text.size() * sizeof(wchar_t)),
                         .Buffer = text.data()};
  OBJECT_ATTRIBUTES attributes{};
  InitializeObjectAttributes(&attributes, &unicode, OBJ_CASE_INSENSITIVE, root, opening.security);
  IO_STATUS_BLOCK io{};
  HANDLE opened = nullptr;
  const NTSTATUS status = create(
      &opened, opening.access, &attributes, &io, nullptr, FILE_ATTRIBUTE_NORMAL, opening.share,
      opening.disposition,
      opening.options | nt::kFileSynchronousIoNonalert | nt::kFileOpenReparsePoint, nullptr, 0);
  wil::unique_hfile handle(opened);
  if (status == nt::kStatusObjectNameNotFound || status == nt::kStatusObjectPathNotFound) {
    return std::unexpected(
        Error::Win32(ERROR_FILE_NOT_FOUND, std::format(L"NtCreateFile({})", path)));
  }
  if (status == nt::kStatusObjectNameCollision) {
    return std::unexpected(Error::Win32(ERROR_FILE_EXISTS, std::format(L"NtCreateFile({})", path)));
  }
  if (!NT_SUCCESS(status)) {
    return std::unexpected(Error::NtStatus(status, std::format(L"NtCreateFile({})", path)));
  }
  return handle;
}

// Fails with ERROR_REPARSE_POINT_ENCOUNTERED for a folder that is a junction or link.
[[nodiscard]] Result<void> CheckPlainFolder(HANDLE folder, const std::wstring& path) {
  FILE_ATTRIBUTE_TAG_INFO tag{};
  if (GetFileInformationByHandleEx(folder, FileAttributeTagInfo, &tag, sizeof(tag)) == 0) {
    return std::unexpected(LastError(std::format(L"GetFileInformationByHandleEx({})", path)));
  }
  if (IsLinkReparseTag(tag.FileAttributes, tag.ReparseTag) ||
      (tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    return std::unexpected(Error::Win32(ERROR_REPARSE_POINT_ENCOUNTERED,
                                        std::format(L"{}: a junction, link or file", path)));
  }
  return {};
}

// The owner and DACL checks of a PrivateFolder or a file read through one.
[[nodiscard]] Result<void> CheckPrivate(HANDLE object, const std::wstring& path) {
  const Result<ProcessUser> user = ProcessUser::Query();
  if (!user) {
    return std::unexpected(user.error());
  }
  return CheckOwner(object, path, user->sid()).and_then([&] {
    return CheckNoOtherWriter(object, path, user->sid());
  });
}

}  // namespace

struct PrivateFolder::State {
  wil::unique_hfile handle;
  std::wstring path;
};

struct PrivateFile::State {
  wil::unique_hfile handle;
  std::wstring path;
};

PrivateFolder::PrivateFolder(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
PrivateFolder::PrivateFolder(PrivateFolder&& other) noexcept = default;
PrivateFolder& PrivateFolder::operator=(PrivateFolder&& other) noexcept = default;
PrivateFolder::~PrivateFolder() = default;
const std::wstring& PrivateFolder::path() const noexcept { return state_->path; }

// The checks of each folder above `path`, up to the drive root.
[[nodiscard]] Result<void> CheckAncestors(const std::wstring& path) {
  const Result<ProcessUser> user = ProcessUser::Query();
  if (!user) {
    return std::unexpected(user.error());
  }
  std::wstring current = path;
  for (std::wstring parent = FolderOf(current); !parent.empty() && parent != current;
       current = parent, parent = FolderOf(current)) {
    // A folder to be made is made owner-only, below the ones checked here.
    if (QueryPathKind(parent) == PathKind::kMissing) {
      continue;
    }
    std::wstring final_path;
    const Result<wil::unique_hfile> handle =
        detail::OpenHeldFolder(parent, READ_CONTROL, final_path);
    if (!handle) {
      return std::unexpected(handle.error());
    }
    if (const Result<void> checked = CheckOwner(handle->get(), parent, user->sid()).and_then([&] {
          return detail::CheckNoOtherRenamer(handle->get(), parent, user->sid(),
                                             FolderOf(parent) == parent);
        });
        !checked) {
      return std::unexpected(checked.error());
    }
  }
  return {};
}

Result<PrivateFolder> PrivateFolder::Open(const std::wstring& path, Create create,
                                          Ancestors ancestors) {
  const Result<PathKind> kind = QueryPathKind(path);
  if (!kind) {
    return std::unexpected(kind.error());
  }
  if (*kind == PathKind::kMissing && create == Create::kNo) {
    return std::unexpected(Error::Win32(ERROR_FILE_NOT_FOUND, std::format(L"{}: missing", path)));
  }
  // Before anything is made: a refused folder above leaves nothing behind.
  if (ancestors == Ancestors::kChecked) {
    if (const Result<void> checked = CheckAncestors(path); !checked) {
      return std::unexpected(checked.error());
    }
  }
  if (*kind == PathKind::kMissing) {
    const std::wstring parent = FolderOf(path);
    // A missing parent of a checked folder is made owner-only, so it passes the check itself;
    // otherwise it takes the security its own parent gives it (the settings folder's rule).
    if (QueryPathKind(parent) == PathKind::kMissing && ancestors == Ancestors::kChecked) {
      const Result<HeldDirectory> grandparent =
          HeldDirectory::Open(FolderOf(parent), FinalPath::kMustMatch);
      if (!grandparent) {
        return std::unexpected(grandparent.error());
      }
      const std::wstring_view parent_name =
          std::wstring_view(parent).substr(parent.find_last_of(L'\\') + 1);
      if (const Result<HeldDirectory> made =
              HeldDirectory::CreateOwnerOnly(*grandparent, parent_name);
          !made) {
        return std::unexpected(made.error());
      }
    } else if (const Result<void> made = CreateDirectoryIfMissing(parent); !made) {
      return std::unexpected(made.error());
    }
    const Result<HeldDirectory> held = HeldDirectory::Open(parent, FinalPath::kMustMatch);
    if (!held) {
      return std::unexpected(held.error());
    }
    const std::wstring_view name = std::wstring_view(path).substr(path.find_last_of(L'\\') + 1);
    if (const Result<HeldDirectory> made = HeldDirectory::CreateOwnerOnly(*held, name); !made) {
      return std::unexpected(made.error());
    }
  }
  auto state = std::make_unique<State>();
  Result<wil::unique_hfile> handle = detail::OpenHeldFolder(path, READ_CONTROL, state->path);
  if (!handle) {
    return std::unexpected(handle.error());
  }
  if (const Result<void> checked = CheckPrivate(handle->get(), path); !checked) {
    return std::unexpected(checked.error());
  }
  state->handle = *std::move(handle);
  return PrivateFolder(std::move(state));
}

Result<PrivateFolder> PrivateFolder::Child(std::wstring_view name, Create create) const {
  auto state = std::make_unique<State>();
  state->path = Joined(path(), name);
  std::optional<OwnerOnlyDescriptor> security;
  const Result<ProcessUser> user = ProcessUser::Query();
  if (!user) {
    return std::unexpected(user.error());
  }
  if (create == Create::kIfMissing) {
    Result<OwnerOnlyDescriptor> built = OwnerOnlyDescriptor::For(user->sid());
    if (!built) {
      return std::unexpected(built.error());
    }
    security.emplace(*std::move(built));
  }
  Result<wil::unique_hfile> handle =
      OpenRelative(state_->handle.get(), name, state->path,
                   {.access = kFolderAccess,
                    .share = kFolderShare,
                    .disposition = create == Create::kIfMissing ? nt::kFileOpenIf : nt::kFileOpen,
                    .options = nt::kFileDirectoryFile,
                    .security = security ? security->get() : nullptr});
  if (!handle) {
    return std::unexpected(handle.error());
  }
  if (const Result<void> checked = CheckPlainFolder(handle->get(), state->path).and_then([&] {
        return CheckPrivate(handle->get(), state->path);
      });
      !checked) {
    return std::unexpected(checked.error());
  }
  state->handle = *std::move(handle);
  return PrivateFolder(std::move(state));
}

Result<PrivateFile> PrivateFolder::NewFile(std::wstring_view name) const {
  const Result<ProcessUser> user = ProcessUser::Query();
  if (!user) {
    return std::unexpected(user.error());
  }
  Result<OwnerOnlyDescriptor> security = OwnerOnlyDescriptor::For(user->sid());
  if (!security) {
    return std::unexpected(security.error());
  }
  auto state = std::make_unique<PrivateFile::State>();
  state->path = Joined(path(), name);
  Result<wil::unique_hfile> handle = OpenRelative(state_->handle.get(), name, state->path,
                                                  {.access = kNewFileAccess,
                                                   .share = FILE_SHARE_READ,
                                                   .disposition = nt::kFileCreate,
                                                   .options = nt::kFileNonDirectoryFile,
                                                   .security = security->get()});
  if (!handle) {
    return std::unexpected(handle.error());
  }
  state->handle = *std::move(handle);
  return PrivateFile(std::move(state));
}

Result<PrivateFile> PrivateFolder::ExistingFile(std::wstring_view name) const {
  auto state = std::make_unique<PrivateFile::State>();
  state->path = Joined(path(), name);
  Result<wil::unique_hfile> handle = OpenRelative(state_->handle.get(), name, state->path,
                                                  {.access = kReadFileAccess,
                                                   .share = FILE_SHARE_READ,
                                                   .disposition = nt::kFileOpen,
                                                   .options = nt::kFileNonDirectoryFile,
                                                   .security = nullptr});
  if (!handle) {
    return std::unexpected(handle.error());
  }
  if (const Result<void> checked = CheckSingleFile(handle->get(), state->path).and_then([&] {
        return CheckPrivate(handle->get(), state->path);
      });
      !checked) {
    return std::unexpected(checked.error());
  }
  state->handle = *std::move(handle);
  return PrivateFile(std::move(state));
}

Result<void> PrivateFolder::RemoveFile(std::wstring_view name) const {
  const std::wstring file = Joined(path(), name);
  const Result<wil::unique_hfile> handle = OpenRelative(state_->handle.get(), name, file,
                                                        {.access = kDeleteAccess,
                                                         .share = kShareAll,
                                                         .disposition = nt::kFileOpen,
                                                         .options = nt::kFileNonDirectoryFile,
                                                         .security = nullptr});
  if (!handle) {
    return std::unexpected(handle.error());
  }
  FILE_DISPOSITION_INFO disposition{.DeleteFile = TRUE};
  if (SetFileInformationByHandle(handle->get(), FileDispositionInfo, &disposition,
                                 sizeof(disposition)) == 0) {
    return std::unexpected(LastError(std::format(L"delete {}", file)));
  }
  return {};
}

PrivateFile::PrivateFile(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
PrivateFile::PrivateFile(PrivateFile&& other) noexcept = default;
PrivateFile& PrivateFile::operator=(PrivateFile&& other) noexcept = default;
PrivateFile::~PrivateFile() = default;

Result<void> PrivateFile::Write(std::span<const std::byte> bytes) const {
  if (bytes.size() > std::numeric_limits<DWORD>::max()) {
    return std::unexpected(
        Error::Win32(ERROR_ARITHMETIC_OVERFLOW, std::format(L"WriteFile({})", state_->path)));
  }
  const auto count = static_cast<DWORD>(bytes.size());
  DWORD written = 0;
  if (WriteFile(state_->handle.get(), bytes.data(), count, &written, nullptr) == 0) {
    return std::unexpected(LastError(std::format(L"WriteFile({})", state_->path)));
  }
  if (written != count) {
    return std::unexpected(
        Error::Win32(ERROR_WRITE_FAULT, std::format(L"WriteFile({})", state_->path)));
  }
  return {};
}

Result<std::vector<std::byte>> PrivateFile::Read(ByteRange range) const {
  LARGE_INTEGER start{};
  start.QuadPart = static_cast<LONGLONG>(range.offset);
  if (SetFilePointerEx(state_->handle.get(), start, nullptr, FILE_BEGIN) == 0) {
    return std::unexpected(LastError(std::format(L"SetFilePointerEx({})", state_->path)));
  }
  return ReadBytes(state_->handle.get(), range.count, state_->path);
}

Result<std::uint64_t> PrivateFile::Size() const {
  LARGE_INTEGER size{};
  if (GetFileSizeEx(state_->handle.get(), &size) == 0) {
    return std::unexpected(LastError(std::format(L"GetFileSizeEx({})", state_->path)));
  }
  return static_cast<std::uint64_t>(size.QuadPart);
}

// SetFileInformationByHandle(FileRenameInfo) turns a relative FileName into a full DOS path before
// it calls the kernel, and a full path beside a RootDirectory is ERROR_INVALID_PARAMETER: the
// rename goes to NtSetInformationFile, which takes the name relative to the folder handle.
Result<void> PrivateFile::MoveInto(const PrivateFolder& folder, std::wstring_view name) const {
  const nt::NtSetInformationFileFn set = nt::Ntdll().set_information_file;
  if (set == nullptr) {
    return std::unexpected(Error::Win32(ERROR_PROC_NOT_FOUND, L"ntdll.dll!NtSetInformationFile"));
  }
  const std::size_t name_bytes = name.size() * sizeof(wchar_t);
  // FILE_RENAME_INFO has FILE_RENAME_INFORMATION's layout and ends in the first character of the
  // name; operator new aligns the buffer.
  std::vector<std::byte> buffer(sizeof(FILE_RENAME_INFO) + name_bytes);
  auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
  // ReplaceIfExists, the first member, shares a union with Flags: written as bytes.
  const BOOLEAN replace = TRUE;
  std::memcpy(buffer.data(), &replace, sizeof(replace));
  info->RootDirectory = folder.state_->handle.get();
  info->FileNameLength = static_cast<DWORD>(name_bytes);
  std::memcpy(&buffer.at(offsetof(FILE_RENAME_INFO, FileName)), name.data(), name_bytes);
  IO_STATUS_BLOCK io{};
  const NTSTATUS status = set(state_->handle.get(), &io, info, static_cast<ULONG>(buffer.size()),
                              nt::kFileRenameInformation);
  if (!NT_SUCCESS(status)) {
    return std::unexpected(Error::NtStatus(
        status, std::format(L"rename {} to {}", state_->path, Joined(folder.path(), name))));
  }
  state_->path = Joined(folder.path(), name);
  return {};
}

Result<void> PrivateFile::Delete() const {
  FILE_DISPOSITION_INFO disposition{.DeleteFile = TRUE};
  if (SetFileInformationByHandle(state_->handle.get(), FileDispositionInfo, &disposition,
                                 sizeof(disposition)) == 0) {
    return std::unexpected(LastError(std::format(L"delete {}", state_->path)));
  }
  return {};
}

}  // namespace qi::native
