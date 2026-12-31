#pragma once

// The security checks of the folders QInternals creates or trusts: the process's user, the
// owner-only DACL, the owner check, and the check that no other account can write.

#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <expected>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"

namespace qi::native::detail {

// The inheritance an owner-only entry carries: files and folders created below.
inline constexpr DWORD kOwnerOnlyInheritance = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;

// The last error with `operation`.
[[nodiscard]] inline Error SecurityError(const std::wstring& operation) {
  const DWORD error = GetLastError();
  return Error::Win32(error, operation);
}

// The process token's user SID, in a buffer that holds the TOKEN_USER it came from.
class ProcessUser {
 public:
  [[nodiscard]] static Result<ProcessUser> Query() {
    wil::unique_handle token;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put()) == 0) {
      return std::unexpected(SecurityError(L"OpenProcessToken(TOKEN_QUERY)"));
    }
    DWORD size = 0;
    static_cast<void>(GetTokenInformation(token.get(), ::TokenUser, nullptr, 0, &size));
    if (size < sizeof(TOKEN_USER)) {
      return std::unexpected(SecurityError(L"GetTokenInformation(TokenUser) size"));
    }
    ProcessUser user;
    // TOKEN_USER holds a pointer: the buffer is pointer-aligned.
    user.buffer_.resize((size + sizeof(void*) - 1) / sizeof(void*));
    if (GetTokenInformation(token.get(), ::TokenUser, static_cast<void*>(user.buffer_.data()), size,
                            &size) == 0) {
      return std::unexpected(SecurityError(L"GetTokenInformation(TokenUser)"));
    }
    return user;
  }

  [[nodiscard]] PSID sid() const noexcept {
    return reinterpret_cast<const TOKEN_USER*>(buffer_.data())->User.Sid;
  }

 private:
  std::vector<void*> buffer_;
};

// An ACL with one allow entry for `sid`: full access, inherited by child files and folders.
[[nodiscard]] Result<std::vector<std::byte>> OwnerOnlyAcl(PSID sid);

// Whether the DACL on `folder` is protected and holds one allow entry: the user, FILE_ALL_ACCESS,
// inherited by files and folders.
[[nodiscard]] Result<bool> AclIsOwnerOnly(HANDLE folder, const std::wstring& name, PSID user);

// The accounts the checks below trust: `user`, SYSTEM, the Administrators group and
// TrustedInstaller, which owns the system's folders.

// Whether the owner of `object`, open with READ_CONTROL, is `user` itself: no group, no other
// trusted account.
[[nodiscard]] Result<bool> OwnedBy(HANDLE object, const std::wstring& name, PSID user);
// Whether it is TrustedInstaller, SYSTEM or the Administrators group.
[[nodiscard]] Result<bool> OwnedBySystem(HANDLE object, const std::wstring& name);

// Whether `folder`, open with READ_CONTROL, is owned by one of those three and CheckNoOtherWriter
// finds no writer but them; an error when its security cannot be read.
[[nodiscard]] Result<bool> IsSystemFolder(HANDLE folder, const std::wstring& name);

// Fails with ERROR_INVALID_OWNER when `object` belongs to an account the checks do not trust: an
// owner can open the object again whatever its DACL says.
[[nodiscard]] Result<void> CheckOwner(HANDLE object, const std::wstring& name, PSID user);

// Fails with ERROR_ACCESS_DENIED, naming the account, when the DACL of `object` lets an account the
// checks do not trust write, create or delete in it, or change its security; also for a null DACL
// and for an entry of a type this check does not read. Entries that apply to children only are
// passed over. This and the two checks below take the condition of a conditional entry as true.
[[nodiscard]] Result<void> CheckNoOtherWriter(HANDLE object, const std::wstring& name, PSID user);

// CheckNoOtherWriter for what will be made in `folder` with the security it inherits: the entries
// that apply to children. CREATOR OWNER is passed over, since it stands for the new object's owner.
[[nodiscard]] Result<void> CheckNoOtherHeir(HANDLE folder, const std::wstring& name, PSID user);

// Fails with ERROR_ACCESS_DENIED, naming the account, when the DACL of `object` lets an untrusted
// account delete it or what it holds (DELETE, FILE_DELETE_CHILD) or change its security: the
// check of a folder above a PrivateFolder, which such an account could rename away and replace.
// For a volume `root`, DELETE is not counted: a root cannot be renamed or deleted.
[[nodiscard]] Result<void> CheckNoOtherRenamer(HANDLE object, const std::wstring& name, PSID user,
                                               bool root);

// Opens the folder `path` as HeldDirectory::Open does under FinalPath::kMustMatch, with `extra`
// access; sets `final_path`. Defined in folders.cpp.
[[nodiscard]] Result<wil::unique_hfile> OpenHeldFolder(const std::wstring& path, DWORD extra,
                                                       std::wstring& final_path);

// An owner-only security descriptor for a new file or folder: owned by `user`, its DACL protected
// with one entry for `user`. Holds the ACL it points at; `user` must outlive it.
class OwnerOnlyDescriptor {
 public:
  [[nodiscard]] static Result<OwnerOnlyDescriptor> For(PSID user);
  // The DACL pointer stays valid: a move keeps the vector's buffer.
  OwnerOnlyDescriptor(OwnerOnlyDescriptor&&) noexcept = default;
  OwnerOnlyDescriptor& operator=(OwnerOnlyDescriptor&&) noexcept = default;
  OwnerOnlyDescriptor(const OwnerOnlyDescriptor&) = delete;
  OwnerOnlyDescriptor& operator=(const OwnerOnlyDescriptor&) = delete;
  ~OwnerOnlyDescriptor() = default;

  [[nodiscard]] SECURITY_DESCRIPTOR* get() noexcept { return &descriptor_; }

 private:
  OwnerOnlyDescriptor() = default;
  std::vector<std::byte> acl_;
  SECURITY_DESCRIPTOR descriptor_{};
};

// A security descriptor for a new file or folder that takes the entries its folder gives it, and
// full access for Administrators and SYSTEM where the folder gives none (a defaulted DACL). Its
// owner is the Administrators group: an owner can change the DACL, so the user must not be it. A
// process without that group and without administrator rights leaves the owner to Windows, since it
// can make nothing the user could not.
class InheritedDescriptor {
 public:
  // Fails with ERROR_INVALID_OWNER in a process that has administrator rights, or whose rights
  // cannot be read, and not the Administrators group.
  [[nodiscard]] static Result<InheritedDescriptor> Make();

  [[nodiscard]] SECURITY_DESCRIPTOR* get() noexcept { return &descriptor_; }

 private:
  InheritedDescriptor() = default;
  wil::unique_hlocal_security_descriptor source_;  // Holds the SID and DACL descriptor_ points at.
  SECURITY_DESCRIPTOR descriptor_{};
};

}  // namespace qi::native::detail
