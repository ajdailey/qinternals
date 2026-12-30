#include "qi/native/private_folder.h"

#include <wil/resource.h>
#include <windows.h>
// winternl.h needs windows.h first.
#include <winternl.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "bounded_open.h"
#include "file_handles.h"
#include "folder_security.h"
#include "nt/ntdll.h"
#include "qi/native/folders.h"
#include "qi/native/run_user.h"
#include "qi/native/system_info.h"

namespace qi::native {
namespace {

using detail::CheckNoOtherHeir;
using detail::CheckNoOtherWriter;
using detail::CheckOwner;
using detail::InheritedDescriptor;
using detail::JoinPath;
using detail::OpenRelative;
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

[[nodiscard]] Error LastError(const std::wstring& operation) {
  const DWORD error = GetLastError();
  return Error::Win32(error, operation);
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

// The security of a file or folder to be made in a PrivateFolder.
class NewSecurity {
 public:
  // Owner-only for `user`, which must outlive it; or, for `inherit`, what `folder` gives, which
  // must let no other account write (ERROR_ACCESS_DENIED).
  [[nodiscard]] static Result<NewSecurity> For(HANDLE folder, const std::wstring& path,
                                               bool inherit, PSID user) {
    if (!inherit) {
      return OwnerOnlyDescriptor::For(user).transform(
          [](OwnerOnlyDescriptor&& own) { return NewSecurity(std::move(own)); });
    }
    return CheckNoOtherHeir(folder, path, user)
        .and_then(InheritedDescriptor::Make)
        .transform(
            [](InheritedDescriptor&& inherited) { return NewSecurity(std::move(inherited)); });
  }

  [[nodiscard]] SECURITY_DESCRIPTOR* get() {
    return std::visit([](auto& held) { return held.get(); }, descriptor_);
  }

 private:
  explicit NewSecurity(std::variant<OwnerOnlyDescriptor, InheritedDescriptor> descriptor) noexcept
      : descriptor_(std::move(descriptor)) {}
  std::variant<OwnerOnlyDescriptor, InheritedDescriptor> descriptor_;
};

}  // namespace

struct PrivateFolder::State {
  wil::unique_hfile handle;
  std::wstring path;
  // What is made in the folder, at any level, takes the security of the folder it is made in.
  bool inherit = false;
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

// Holds the existing folder `path`, to make a folder in it. Under kChecked it must be one the run
// may create in.
[[nodiscard]] Result<HeldDirectory> HoldToMakeIn(const std::wstring& path,
                                                 PrivateFolder::Ancestors ancestors,
                                                 const RunUser& user) {
  Result<HeldDirectory> held = HeldDirectory::Open(path, FinalPath::kMustMatch);
  if (held && ancestors == PrivateFolder::Ancestors::kChecked) {
    if (const Result<void> usable = CheckFolderOfUser(*held, user); !usable) {
      return std::unexpected(Error::Win32(PrivateFolder::kCannotMake, usable.error().operation()));
    }
  }
  return held;
}

// Holds the folder `parent`, made through its own held parent when it is missing: owner-only under
// kChecked, so that it passes the check itself, and otherwise with the security its parent gives it
// (the settings folder's rule).
[[nodiscard]] Result<HeldDirectory> HoldParent(const std::wstring& parent,
                                               PrivateFolder::Ancestors ancestors,
                                               const RunUser& user) {
  if (QueryPathKind(parent) != PathKind::kMissing) {
    return HoldToMakeIn(parent, ancestors, user);
  }
  const Result<HeldDirectory> above = HoldToMakeIn(FolderOf(parent), ancestors, user);
  if (!above) {
    return std::unexpected(above.error());
  }
  const std::wstring_view name = std::wstring_view(parent).substr(parent.find_last_of(L'\\') + 1);
  return ancestors == PrivateFolder::Ancestors::kChecked
             ? HeldDirectory::CreateOwnerOnly(*above, name)
             : HeldDirectory::OpenIn(*above, name, IfMissing::kCreate);
}

Result<PrivateFolder> PrivateFolder::Open(const std::wstring& path, Create create,
                                          Ancestors ancestors) {
  return Open(path, create, ancestors, ProcessRunUser());
}

Result<PrivateFolder> PrivateFolder::Open(const std::wstring& path, Create create,
                                          Ancestors ancestors, const RunUser& user) {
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
    const Result<HeldDirectory> held = HoldParent(FolderOf(path), ancestors, user);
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
  if (ancestors == Ancestors::kChecked) {
    const Result<HeldDirectory> held =
        detail::HeldDirectoryAccess::HoldAgain(handle->get(), state->path);
    if (!held) {
      return std::unexpected(held.error());
    }
    state->inherit = !CheckFolderOfUser(*held, user);
  }
  state->handle = *std::move(handle);
  return PrivateFolder(std::move(state));
}

Result<PrivateFolder> PrivateFolder::Child(std::wstring_view name, Create create) const {
  auto state = std::make_unique<State>();
  state->path = JoinPath(path(), name);
  state->inherit = state_->inherit;
  std::optional<NewSecurity> security;
  const Result<ProcessUser> user = ProcessUser::Query();
  if (!user) {
    return std::unexpected(user.error());
  }
  if (create == Create::kIfMissing) {
    Result<NewSecurity> built =
        NewSecurity::For(state_->handle.get(), path(), state_->inherit, user->sid());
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
  Result<NewSecurity> security =
      NewSecurity::For(state_->handle.get(), path(), state_->inherit, user->sid());
  if (!security) {
    return std::unexpected(security.error());
  }
  auto state = std::make_unique<PrivateFile::State>();
  state->path = JoinPath(path(), name);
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
  state->path = JoinPath(path(), name);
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
  return detail::RemoveRelative(state_->handle.get(), name, JoinPath(path(), name));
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

Result<void> PrivateFile::MoveInto(const PrivateFolder& folder, std::wstring_view name) const {
  const std::wstring to = JoinPath(folder.path(), name);
  const NTSTATUS status = detail::SetName({.file = state_->handle.get(),
                                           .folder = folder.state_->handle.get(),
                                           .name = name,
                                           .replace = true});
  if (!NT_SUCCESS(status)) {
    return std::unexpected(
        Error::NtStatus(status, std::format(L"rename {} to {}", state_->path, to)));
  }
  state_->path = to;
  return {};
}

Result<void> PrivateFile::Delete() const {
  return detail::DeleteByHandle(state_->handle.get(), state_->path);
}

}  // namespace qi::native
