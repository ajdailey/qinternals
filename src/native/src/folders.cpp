#include "qi/native/folders.h"

#include <wil/resource.h>
#include <windows.h>
// aclapi.h and sddl.h need windows.h first.
#include <aclapi.h>
#include <sddl.h>

#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "folder_security.h"

namespace qi::native {
namespace {

using detail::AclIsOwnerOnly;
using detail::CheckOwner;
using detail::OwnerOnlyAcl;
using detail::ProcessUser;

constexpr std::uint32_t kReparsePoint = ERROR_REPARSE_POINT_ENCOUNTERED;
// Read and write sharing, no delete: while the handle is open nobody renames or deletes the
// folder. FILE_LIST_DIRECTORY is a read access, so the share mode is recorded and enforced.
constexpr DWORD kHeldShare = FILE_SHARE_READ | FILE_SHARE_WRITE;
constexpr DWORD kHeldAccess = FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE;
constexpr DWORD kFirstPathSize = 260;
constexpr std::wstring_view kLocalPrefix = L"\\\\?\\";
constexpr std::wstring_view kUncPrefix = L"\\\\?\\UNC\\";
constexpr std::wstring_view kVolumePrefix = L"\\\\?\\Volume{";
constexpr std::size_t kDriveRootLength = 3;  // A drive root such as C: and its separator.

[[nodiscard]] Error LastError(const std::wstring& operation) {
  const DWORD error = GetLastError();
  return Error::Win32(error, operation);
}

// The one form both sides of a final-path comparison take: \\?\UNC\ becomes \\, a \\?\ prefix
// is dropped except before Volume{ (a volume without a drive letter has no other name), and a
// trailing separator is dropped except after a root (C:\, \\?\Volume{guid}\).
[[nodiscard]] std::wstring Canonical(std::wstring path) {
  if (path.starts_with(kUncPrefix)) {
    path.replace(0, kUncPrefix.size(), L"\\\\");
  } else if (path.starts_with(kLocalPrefix) && !path.starts_with(kVolumePrefix)) {
    path.erase(0, kLocalPrefix.size());
  }
  const auto is_root = [](const std::wstring& text) {
    return (text.size() == kDriveRootLength && text.at(1) == L':') ||
           (text.starts_with(kVolumePrefix) && text.ends_with(L"}\\"));
  };
  while (path.size() > 1 && (path.back() == L'\\' || path.back() == L'/') && !is_root(path)) {
    path.pop_back();
  }
  return path;
}

// `path` made absolute and long (GetFullPathNameW, GetLongPathNameW where it exists), in
// Canonical form.
[[nodiscard]] Result<std::wstring> Normalize(const std::wstring& path) {
  std::wstring full(kFirstPathSize, L'\0');
  for (;;) {
    const DWORD length =
        GetFullPathNameW(path.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
    if (length == 0) {
      return std::unexpected(LastError(std::format(L"GetFullPathNameW({})", path)));
    }
    if (length < full.size()) {
      full.resize(length);
      break;
    }
    full.resize(length);
  }
  std::wstring longer(full.size() + kFirstPathSize, L'\0');
  const DWORD length =
      GetLongPathNameW(full.c_str(), longer.data(), static_cast<DWORD>(longer.size()));
  if (length != 0 && length < longer.size()) {
    longer.resize(length);
    full = std::move(longer);
  }
  return Canonical(std::move(full));
}

// The handle's final path in `volume` form (VOLUME_NAME_DOS, _GUID or _NT), Canonical.
[[nodiscard]] Result<std::wstring> FinalPathAs(HANDLE handle, const std::wstring& name,
                                               DWORD volume) {
  std::wstring path(kFirstPathSize, L'\0');
  for (;;) {
    const DWORD length = GetFinalPathNameByHandleW(
        handle, path.data(), static_cast<DWORD>(path.size()), FILE_NAME_NORMALIZED | volume);
    if (length == 0) {
      return std::unexpected(LastError(std::format(L"GetFinalPathNameByHandleW({})", name)));
    }
    if (length < path.size()) {
      path.resize(length);
      return Canonical(std::move(path));
    }
    path.resize(length);
  }
}

[[nodiscard]] bool SamePath(const std::wstring& a, const std::wstring& b) noexcept {
  return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(),
                              static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

}  // namespace

// The handle's final path in Canonical form: the DOS name, or, when the DOS form fails with
// ERROR_PATH_NOT_FOUND (what a volume mounted without a drive letter gives), the volume GUID
// name. Any other DOS failure, or both failing, reports the DOS error.
Result<std::wstring> FinalPathOf(HANDLE handle, const std::wstring& name) {
  Result<std::wstring> dos = FinalPathAs(handle, name, VOLUME_NAME_DOS);
  if (dos || dos.error().code() != ERROR_PATH_NOT_FOUND) {
    return dos;
  }
  Result<std::wstring> guid = FinalPathAs(handle, name, VOLUME_NAME_GUID);
  if (guid) {
    return guid;
  }
  return std::unexpected(dos.error());
}

Result<std::wstring> FinalNtPathOf(HANDLE handle, const std::wstring& name) {
  return FinalPathAs(handle, name, VOLUME_NAME_NT);
}

struct HeldDirectory::State {
  wil::unique_hfile handle;
  std::wstring path;
};

namespace {

// Opens `path` as HeldDirectory::Open does, with `extra` access; sets `final_path`.
[[nodiscard]] Result<wil::unique_hfile> OpenHeld(const std::wstring& path, DWORD extra,
                                                 FinalPath check, std::wstring& final_path) {
  const DWORD flags = check == FinalPath::kFollow
                          ? FILE_FLAG_BACKUP_SEMANTICS
                          : FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;
  wil::unique_hfile handle(CreateFileW(path.c_str(), kHeldAccess | extra, kHeldShare, nullptr,
                                       OPEN_EXISTING, flags, nullptr));
  if (!handle) {
    return std::unexpected(LastError(std::format(L"CreateFileW({}, folder)", path)));
  }
  FILE_ATTRIBUTE_TAG_INFO information{};
  if (GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &information,
                                   sizeof(information)) == 0) {
    return std::unexpected(LastError(std::format(L"GetFileInformationByHandleEx({})", path)));
  }
  // A name surrogate (junction, symbolic link, mount point) points elsewhere and is refused. Other
  // tags (a OneDrive placeholder, a deduplicated folder) are served in place. Under kFollow the
  // open already resolved every surrogate, so nothing is refused for its tag.
  if (check != FinalPath::kFollow &&
      IsLinkReparseTag(information.FileAttributes, information.ReparseTag)) {
    return std::unexpected(
        Error::Win32(kReparsePoint, std::format(L"{}: a junction or link, not a folder", path)));
  }
  if ((information.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    return std::unexpected(Error::Win32(ERROR_DIRECTORY, std::format(L"{}: not a folder", path)));
  }
  Result<std::wstring> reached = FinalPathOf(handle.get(), path);
  if (!reached) {
    return std::unexpected(reached.error());
  }
  if (check == FinalPath::kMustMatch) {
    const Result<std::wstring> expected = Normalize(path);
    if (!expected) {
      return std::unexpected(expected.error());
    }
    if (!SamePath(*reached, *expected)) {
      return std::unexpected(Error::Win32(
          kReparsePoint, std::format(L"{}: the handle reached {}", *expected, *reached)));
    }
  }
  final_path = *std::move(reached);
  return handle;
}

}  // namespace

Result<wil::unique_hfile> detail::OpenHeldFolder(const std::wstring& path, DWORD extra,
                                                 std::wstring& final_path) {
  return OpenHeld(path, extra, FinalPath::kMustMatch, final_path);
}

Result<HeldDirectory> HeldDirectory::Open(const std::wstring& path, FinalPath check) {
  auto state = std::make_unique<State>();
  Result<wil::unique_hfile> handle = OpenHeld(path, 0, check, state->path);
  if (!handle) {
    return std::unexpected(handle.error());
  }
  state->handle = *std::move(handle);
  return HeldDirectory(std::move(state));
}

Result<HeldDirectory> HeldDirectory::CreateOwnerOnly(const HeldDirectory& parent,
                                                     std::wstring_view name) {
  const std::wstring folder = parent.Child(name);
  const Result<ProcessUser> user = ProcessUser::Query();
  if (!user) {
    return std::unexpected(user.error());
  }
  Result<std::vector<std::byte>> acl = OwnerOnlyAcl(user->sid());
  if (!acl) {
    return std::unexpected(acl.error());
  }
  auto* dacl = reinterpret_cast<PACL>(acl->data());
  SECURITY_DESCRIPTOR descriptor{};
  // The owner too: the token's default owner can be a group CheckOwner refuses.
  if (InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) == 0 ||
      SetSecurityDescriptorOwner(&descriptor, user->sid(), FALSE) == 0 ||
      SetSecurityDescriptorDacl(&descriptor, TRUE, dacl, FALSE) == 0 ||
      SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED) == 0) {
    return std::unexpected(LastError(L"owner-only security descriptor"));
  }
  SECURITY_ATTRIBUTES attributes{.nLength = sizeof(SECURITY_ATTRIBUTES),
                                 .lpSecurityDescriptor = &descriptor,
                                 .bInheritHandle = FALSE};
  if (CreateDirectoryW(folder.c_str(), &attributes) == 0) {
    const DWORD error = GetLastError();
    if (error != ERROR_ALREADY_EXISTS) {
      return std::unexpected(Error::Win32(error, std::format(L"CreateDirectoryW({})", folder)));
    }
  }
  // An existing name is checked and repaired through the held handle, never by name: a junction
  // planted as the folder would otherwise send the repair to its target.
  auto state = std::make_unique<State>();
  Result<wil::unique_hfile> handle =
      OpenHeld(folder, READ_CONTROL | WRITE_DAC, FinalPath::kMustMatch, state->path);
  if (!handle) {
    // Another account's folder can refuse WRITE_DAC and still let its owner be read: the reason.
    if (handle.error().code() == ERROR_ACCESS_DENIED) {
      const Result<wil::unique_hfile> readable =
          OpenHeld(folder, READ_CONTROL, FinalPath::kMustMatch, state->path);
      if (readable) {
        if (const Result<void> owner = CheckOwner(readable->get(), folder, user->sid()); !owner) {
          return std::unexpected(owner.error());
        }
      } else if (readable.error().code() == ERROR_ACCESS_DENIED) {
        return std::unexpected(Error::Win32(
            ERROR_ACCESS_DENIED,
            std::format(
                L"{}: admits neither this user nor a read of its owner; another account can "
                L"own it",
                folder)));
      }
    }
    return std::unexpected(handle.error());
  }
  if (const Result<void> owner = CheckOwner(handle->get(), folder, user->sid()); !owner) {
    return std::unexpected(owner.error());
  }
  Result<bool> owner_only = AclIsOwnerOnly(handle->get(), folder, user->sid());
  if (owner_only && !*owner_only) {
    const DWORD status =
        SetSecurityInfo(handle->get(), SE_FILE_OBJECT,
                        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
                        nullptr, dacl, nullptr);
    if (status != ERROR_SUCCESS) {
      return std::unexpected(Error::Win32(status, std::format(L"SetSecurityInfo({})", folder)));
    }
    owner_only = AclIsOwnerOnly(handle->get(), folder, user->sid());
  }
  if (!owner_only) {
    return std::unexpected(owner_only.error());
  }
  if (!*owner_only) {
    return std::unexpected(Error::Win32(ERROR_INVALID_SECURITY_DESCR,
                                        std::format(L"{}: DACL is not owner-only", folder)));
  }
  state->handle = *std::move(handle);
  return HeldDirectory(std::move(state));
}

HeldDirectory::HeldDirectory(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
HeldDirectory::HeldDirectory(HeldDirectory&& other) noexcept = default;
HeldDirectory& HeldDirectory::operator=(HeldDirectory&& other) noexcept = default;
HeldDirectory::~HeldDirectory() = default;

const std::wstring& HeldDirectory::path() const noexcept { return state_->path; }

std::optional<bool> HeldDirectory::IsAtOrUnder(const HeldDirectory& folder) const {
  return PathIsAtOrUnder(state_->path, folder.state_->path);
}

std::wstring HeldDirectory::Child(std::wstring_view name) const {
  std::wstring child = state_->path;
  if (!child.ends_with(L'\\')) {
    child.push_back(L'\\');
  }
  child.append(name);
  return child;
}

Result<void> CreateDirectoryIfMissing(const std::wstring& folder) {
  if (CreateDirectoryW(folder.c_str(), nullptr) == 0) {
    const DWORD error = GetLastError();
    if (error != ERROR_ALREADY_EXISTS) {
      return std::unexpected(Error::Win32(error, std::format(L"CreateDirectoryW({})", folder)));
    }
  }
  return {};
}

Result<void> RemoveEmptyDirectory(const std::wstring& folder) {
  if (RemoveDirectoryW(folder.c_str()) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"RemoveDirectoryW({})", folder)));
  }
  return {};
}

Result<bool> HasOwnerOnlyAcl(const std::wstring& folder) {
  const Result<ProcessUser> user = ProcessUser::Query();
  if (!user) {
    return std::unexpected(user.error());
  }
  std::wstring final_path;
  const Result<wil::unique_hfile> handle =
      OpenHeld(folder, READ_CONTROL, FinalPath::kAccept, final_path);
  if (!handle) {
    return std::unexpected(handle.error());
  }
  return AclIsOwnerOnly(handle->get(), folder, user->sid());
}

std::optional<bool> PathIsAtOrUnder(std::wstring_view path, std::wstring_view folder) {
  if (path.starts_with(kVolumePrefix) != folder.starts_with(kVolumePrefix)) {
    return std::nullopt;  // A DOS name and a volume GUID name: not comparable.
  }
  // Copies for bugprone-suspicious-stringview-data-usage: the call takes explicit lengths.
  const std::wstring path_text(path);
  const std::wstring folder_text(folder);
  if (path.size() < folder.size() ||
      CompareStringOrdinal(path_text.c_str(), static_cast<int>(folder.size()), folder_text.c_str(),
                           static_cast<int>(folder.size()), TRUE) != CSTR_EQUAL) {
    return false;
  }
  return path.size() == folder.size() || path.at(folder.size()) == L'\\' || folder.ends_with(L'\\');
}

bool IsLinkReparseTag(std::uint32_t attributes, std::uint32_t tag) noexcept {
  return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && IsReparseTagNameSurrogate(tag);
}

}  // namespace qi::native
