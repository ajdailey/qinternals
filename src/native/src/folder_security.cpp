#include "folder_security.h"

#include <wil/resource.h>
#include <windows.h>
// aclapi.h and sddl.h need windows.h first.
#include <aclapi.h>
#include <sddl.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/native/elevation.h"

namespace qi::native::detail {
namespace {

// What lets an account change a folder's content or security.
constexpr ACCESS_MASK kWriteAccess = FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA |
                                     FILE_WRITE_ATTRIBUTES | FILE_DELETE_CHILD | DELETE |
                                     WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;

// What lets an account rename or delete a folder, or what is in it: on the folder, DELETE; on its
// parent, FILE_DELETE_CHILD; on either, a change of its security.
constexpr ACCESS_MASK kRenameAccess =
    DELETE | FILE_DELETE_CHILD | WRITE_DAC | WRITE_OWNER | GENERIC_ALL;

// NT SERVICE\TrustedInstaller, which owns the system's folders, drive roots included.
constexpr std::wstring_view kTrustedInstaller =
    L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464";

[[nodiscard]] bool IsTrustedInstaller(PSID sid) {
  wil::unique_hlocal_string text;
  return ConvertSidToStringSidW(sid, text.put()) != 0 && text && text.get() == kTrustedInstaller;
}

[[nodiscard]] bool IsSystemAccount(PSID sid) {
  return IsWellKnownSid(sid, WinLocalSystemSid) != 0 ||
         IsWellKnownSid(sid, WinBuiltinAdministratorsSid) != 0 || IsTrustedInstaller(sid);
}

[[nodiscard]] bool IsTrusted(PSID sid, PSID user) {
  return EqualSid(sid, user) != 0 || IsSystemAccount(sid);
}

[[nodiscard]] std::wstring SidText(PSID sid) {
  wil::unique_hlocal_string text;
  return ConvertSidToStringSidW(sid, text.put()) != 0 && text ? std::wstring(text.get())
                                                              : std::wstring(L"unknown SID");
}

}  // namespace

Result<std::vector<std::byte>> OwnerOnlyAcl(PSID sid) {
  const DWORD sid_size = GetLengthSid(sid);
  // Under 100 bytes: a SID is at most 68 (SECURITY_MAX_SID_SIZE).
  const auto size =
      static_cast<DWORD>(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) + sid_size);
  // ACL entries are DWORD-aligned; the vector's allocation is aligned for any scalar.
  std::vector<std::byte> acl(size);
  auto* header = reinterpret_cast<PACL>(acl.data());
  if (InitializeAcl(header, size, ACL_REVISION) == 0) {
    return std::unexpected(SecurityError(L"InitializeAcl"));
  }
  if (AddAccessAllowedAceEx(header, ACL_REVISION, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE,
                            FILE_ALL_ACCESS, sid) == 0) {
    return std::unexpected(SecurityError(L"AddAccessAllowedAceEx"));
  }
  return acl;
}

Result<bool> AclIsOwnerOnly(HANDLE folder, const std::wstring& name, PSID user) {
  PACL dacl = nullptr;
  wil::unique_hlocal descriptor;
  const DWORD status = GetSecurityInfo(folder, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                                       nullptr, &dacl, nullptr, descriptor.put());
  if (status != ERROR_SUCCESS) {
    return std::unexpected(Error::Win32(status, std::format(L"GetSecurityInfo({})", name)));
  }
  if (!descriptor) {
    return std::unexpected(
        Error::Win32(ERROR_INVALID_SECURITY_DESCR, std::format(L"GetSecurityInfo({})", name)));
  }
  SECURITY_DESCRIPTOR_CONTROL control = 0;
  DWORD revision = 0;
  if (GetSecurityDescriptorControl(descriptor.get(), &control, &revision) == 0) {
    return std::unexpected(SecurityError(L"GetSecurityDescriptorControl"));
  }
  // A null DACL grants everyone full access.
  if (dacl == nullptr || (control & SE_DACL_PROTECTED) == 0 || dacl->AceCount != 1) {
    return false;
  }
  void* entry = nullptr;
  if (GetAce(dacl, 0, &entry) == 0 || entry == nullptr) {
    return std::unexpected(SecurityError(L"GetAce"));
  }
  auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(entry);
  if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
      (ace->Header.AceFlags & kOwnerOnlyInheritance) != kOwnerOnlyInheritance ||
      (ace->Mask & FILE_ALL_ACCESS) != FILE_ALL_ACCESS) {
    return false;
  }
  return EqualSid(&ace->SidStart, user) != 0;
}

namespace {

// An object's owner, in the descriptor that holds it.
struct Owner {
  wil::unique_hlocal descriptor;
  PSID sid = nullptr;
};

[[nodiscard]] Result<Owner> OwnerOf(HANDLE object, const std::wstring& name) {
  Owner owner;
  const DWORD status =
      GetSecurityInfo(object, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner.sid, nullptr,
                      nullptr, nullptr, owner.descriptor.put());
  if (status != ERROR_SUCCESS) {
    return std::unexpected(Error::Win32(status, std::format(L"GetSecurityInfo({}, owner)", name)));
  }
  if (owner.sid == nullptr) {
    return std::unexpected(Error::Win32(ERROR_INVALID_OWNER, std::format(L"{}: no owner", name)));
  }
  return owner;
}

}  // namespace

Result<bool> OwnedBy(HANDLE object, const std::wstring& name, PSID user) {
  return OwnerOf(object, name).transform([user](const Owner& owner) {
    return EqualSid(owner.sid, user) != 0;
  });
}

Result<bool> OwnedBySystem(HANDLE object, const std::wstring& name) {
  return OwnerOf(object, name).transform([](const Owner& owner) {
    return IsSystemAccount(owner.sid);
  });
}

Result<void> CheckOwner(HANDLE folder, const std::wstring& name, PSID user) {
  const Result<Owner> owner = OwnerOf(folder, name);
  if (!owner) {
    return std::unexpected(owner.error());
  }
  if (IsTrusted(owner->sid, user)) {
    return {};
  }
  return std::unexpected(
      Error::Win32(ERROR_INVALID_OWNER,
                   std::format(L"{}: owned by another account ({})", name, SidText(owner->sid))));
}

namespace {

// The entries of a DACL that CheckNoOther reads: those for the object, or those its children take.
enum class Entries : std::uint8_t { kOwn, kInherited };

// Whether `ace_flags` puts an entry in `entries`.
[[nodiscard]] bool IsIn(Entries entries, BYTE ace_flags) noexcept {
  return entries == Entries::kOwn ? (ace_flags & INHERIT_ONLY_ACE) == 0
                                  : (ace_flags & (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE)) != 0;
}

// Whether `type` is of an allow entry; its condition counts as true. ACCESS_ALLOWED_CALLBACK_ACE
// has its mask and SID where ACCESS_ALLOWED_ACE has them.
[[nodiscard]] bool IsAllowed(BYTE type) noexcept {
  return type == ACCESS_ALLOWED_ACE_TYPE || type == ACCESS_ALLOWED_CALLBACK_ACE_TYPE;
}
[[nodiscard]] bool IsDenied(BYTE type) noexcept {
  return type == ACCESS_DENIED_ACE_TYPE || type == ACCESS_DENIED_CALLBACK_ACE_TYPE;
}

// Names an untrusted account, and `verb`, to which an allow entry in `entries` of `object`'s DACL
// gives any right of `rights`, or why that is not known from the DACL; nullopt when none has one.
// An error when the DACL cannot be read.
[[nodiscard]] Result<std::optional<std::wstring>> FindOther(HANDLE object, const std::wstring& name,
                                                            PSID user, Entries entries,
                                                            ACCESS_MASK rights,
                                                            std::wstring_view verb) {
  PACL dacl = nullptr;
  wil::unique_hlocal descriptor;
  const DWORD status = GetSecurityInfo(object, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                                       nullptr, &dacl, nullptr, descriptor.put());
  if (status != ERROR_SUCCESS) {
    return std::unexpected(Error::Win32(status, std::format(L"GetSecurityInfo({}, DACL)", name)));
  }
  // A null DACL grants everyone full access.
  if (dacl == nullptr) {
    return std::format(L"{}: no DACL, so anyone can {}", name, verb);
  }
  for (DWORD i = 0; i < dacl->AceCount; ++i) {
    void* entry = nullptr;
    if (GetAce(dacl, i, &entry) == 0 || entry == nullptr) {
      return std::unexpected(SecurityError(L"GetAce"));
    }
    const auto* header = static_cast<const ACE_HEADER*>(entry);
    if (!IsIn(entries, header->AceFlags) || IsDenied(header->AceType)) {
      continue;
    }
    if (!IsAllowed(header->AceType)) {
      return std::format(L"{}: an access entry of type {} is not read", name, header->AceType);
    }
    auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(entry);
    const bool owner =
        entries == Entries::kInherited && IsWellKnownSid(&ace->SidStart, WinCreatorOwnerSid) != 0;
    if ((ace->Mask & rights) != 0 && !owner && !IsTrusted(&ace->SidStart, user)) {
      return std::format(L"{}: another account ({}) can {}", name, SidText(&ace->SidStart), verb);
    }
  }
  return std::nullopt;
}

// Fails with ERROR_ACCESS_DENIED for what FindOther finds.
[[nodiscard]] Result<void> CheckNoOther(HANDLE object, const std::wstring& name, PSID user,
                                        Entries entries, ACCESS_MASK rights,
                                        std::wstring_view verb) {
  return FindOther(object, name, user, entries, rights, verb)
      .and_then([](const std::optional<std::wstring>& other) -> Result<void> {
        if (other) {
          return std::unexpected(Error::Win32(ERROR_ACCESS_DENIED, *other));
        }
        return {};
      });
}

constexpr std::wstring_view kWriteInIt = L"write in it";

}  // namespace

Result<void> CheckNoOtherWriter(HANDLE object, const std::wstring& name, PSID user) {
  return CheckNoOther(object, name, user, Entries::kOwn, kWriteAccess, kWriteInIt);
}

Result<bool> IsSystemFolder(HANDLE folder, const std::wstring& name) {
  const Result<Owner> owner = OwnerOf(folder, name);
  if (!owner) {
    return std::unexpected(owner.error());
  }
  if (!IsSystemAccount(owner->sid)) {
    return false;
  }
  // A system account as the trusted user trusts no one more.
  return FindOther(folder, name, owner->sid, Entries::kOwn, kWriteAccess, kWriteInIt)
      .transform([](const std::optional<std::wstring>& other) { return !other; });
}

Result<void> CheckNoOtherHeir(HANDLE folder, const std::wstring& name, PSID user) {
  return CheckNoOther(folder, name, user, Entries::kInherited, kWriteAccess,
                      L"write in what is made in it");
}

Result<void> CheckNoOtherRenamer(HANDLE object, const std::wstring& name, PSID user, bool root) {
  // A volume root cannot be renamed or deleted: DELETE on it grants nothing.
  return CheckNoOther(object, name, user, Entries::kOwn,
                      root ? kRenameAccess & ~ACCESS_MASK{DELETE} : kRenameAccess,
                      L"rename or delete what it holds");
}

Result<OwnerOnlyDescriptor> OwnerOnlyDescriptor::For(PSID user) {
  Result<std::vector<std::byte>> acl = OwnerOnlyAcl(user);
  if (!acl) {
    return std::unexpected(acl.error());
  }
  OwnerOnlyDescriptor built;
  built.acl_ = *std::move(acl);
  auto* dacl = reinterpret_cast<PACL>(built.acl_.data());
  // The owner too: the token's default owner can be a group CheckOwner refuses.
  if (InitializeSecurityDescriptor(&built.descriptor_, SECURITY_DESCRIPTOR_REVISION) == 0 ||
      SetSecurityDescriptorOwner(&built.descriptor_, user, FALSE) == 0 ||
      SetSecurityDescriptorDacl(&built.descriptor_, TRUE, dacl, FALSE) == 0 ||
      SetSecurityDescriptorControl(&built.descriptor_, SE_DACL_PROTECTED, SE_DACL_PROTECTED) == 0) {
    return std::unexpected(SecurityError(L"owner-only security descriptor"));
  }
  return built;
}

Result<InheritedDescriptor> InheritedDescriptor::Make() {
  InheritedDescriptor built;
  if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"O:BAD:(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)", SDDL_REVISION_1, built.source_.put(),
          nullptr) == 0) {
    return std::unexpected(SecurityError(L"inherited security descriptor"));
  }
  PSID administrators = nullptr;
  PACL dacl = nullptr;
  BOOL present = FALSE;
  BOOL defaulted = FALSE;
  BOOL member = FALSE;
  if (GetSecurityDescriptorOwner(built.source_.get(), &administrators, &defaulted) == 0 ||
      GetSecurityDescriptorDacl(built.source_.get(), &present, &dacl, &defaulted) == 0 ||
      CheckTokenMembership(nullptr, administrators, &member) == 0 ||
      InitializeSecurityDescriptor(&built.descriptor_, SECURITY_DESCRIPTOR_REVISION) == 0 ||
      // Defaulted: Windows takes it only where the folder has no entries for what is made in it.
      SetSecurityDescriptorDacl(&built.descriptor_, TRUE, dacl, TRUE) == 0) {
    return std::unexpected(SecurityError(L"inherited security descriptor"));
  }
  if (member != FALSE) {
    if (SetSecurityDescriptorOwner(&built.descriptor_, administrators, FALSE) == 0) {
      return std::unexpected(SecurityError(L"inherited security descriptor"));
    }
    return built;
  }
  const Result<Elevation> elevation = QueryElevation();
  if (!elevation || elevation->elevated) {
    return std::unexpected(Error::Win32(ERROR_INVALID_OWNER,
                                        L"administrator rights without the Administrators group"));
  }
  return built;
}

}  // namespace qi::native::detail
