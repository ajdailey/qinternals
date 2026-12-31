#include "restricted_descriptor.h"

#include <wil/resource.h>
#include <windows.h>
// aclapi.h and sddl.h need windows.h first.
#include <aclapi.h>
#include <sddl.h>

#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "bounded_open.h"
#include "folder_security.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"

namespace qi::native::detail {
namespace {

constexpr ULONG kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

// Whether the volume of `folder` is known to keep no access lists.
[[nodiscard]] bool KeepsNoAccessLists(HANDLE folder) noexcept {
  DWORD flags = 0;
  return GetVolumeInformationByHandleW(folder, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) !=
             0 &&
         (flags & FILE_PERSISTENT_ACLS) == 0;
}

[[nodiscard]] bool OnServer(HANDLE folder) noexcept {
  FILE_REMOTE_PROTOCOL_INFO info{};
  return GetFileInformationByHandleEx(folder, FileRemoteProtocolInfo, &info, sizeof(info)) != 0;
}

[[nodiscard]] bool MayRead(PSID sid, PSID user) noexcept {
  return EqualSid(sid, user) != 0 || IsWellKnownSid(sid, WinLocalSystemSid) != 0 ||
         IsWellKnownSid(sid, WinBuiltinAdministratorsSid) != 0;
}

// The file rights in an entry's `mask`, generic ones mapped.
[[nodiscard]] ACCESS_MASK RightsOf(ACCESS_MASK mask) noexcept {
  GENERIC_MAPPING mapping{.GenericRead = FILE_GENERIC_READ,
                          .GenericWrite = FILE_GENERIC_WRITE,
                          .GenericExecute = FILE_GENERIC_EXECUTE,
                          .GenericAll = FILE_ALL_ACCESS};
  MapGenericMask(&mask, &mapping);
  return mask;
}

// Makes the DACL of `descriptor` a new file's own: protected, no entry marked as inherited. False
// for no DACL, one with an entry for another account or of another type, and one that does not let
// `user` read: the user's own entries must give it, since a program that does not run as
// administrator has no use of the Administrators group's, and an entry that denies reading counts
// for whichever account it is.
[[nodiscard]] bool TakeOver(PSECURITY_DESCRIPTOR descriptor, PACL dacl, PSID user) noexcept {
  if (dacl == nullptr) {
    return false;  // Everyone has full access.
  }
  ACCESS_MASK missing = FILE_GENERIC_READ;  // The rights to read that no entry gives `user` yet.
  for (DWORD i = 0; i < dacl->AceCount; ++i) {
    void* entry = nullptr;
    if (GetAce(dacl, i, &entry) == 0 || entry == nullptr) {
      return false;
    }
    auto* header = static_cast<ACE_HEADER*>(entry);
    const bool applies = (header->AceFlags & INHERIT_ONLY_ACE) == 0;
    if (header->AceType == ACCESS_ALLOWED_ACE_TYPE) {
      auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(entry);
      if (!MayRead(&allowed->SidStart, user)) {
        return false;
      }
      if (applies && EqualSid(&allowed->SidStart, user) != 0) {
        missing &= ~RightsOf(allowed->Mask);
      }
    } else if (header->AceType != ACCESS_DENIED_ACE_TYPE ||
               (applies && (RightsOf(static_cast<ACCESS_DENIED_ACE*>(entry)->Mask) &
                            FILE_GENERIC_READ) != 0)) {
      return false;
    }
    header->AceFlags &= static_cast<BYTE>(~INHERITED_ACE);
  }
  return missing == 0 &&
         SetSecurityDescriptorControl(descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED) != 0;
}

// The descriptor of the file `name`, when TakeOver takes it; null otherwise.
[[nodiscard]] wil::unique_hlocal_security_descriptor NarrowDescriptorOf(HANDLE folder,
                                                                        std::wstring_view name,
                                                                        const std::wstring& path,
                                                                        PSID user) {
  const Result<wil::unique_hfile> file =
      OpenRelative(folder, name, path, {.access = READ_CONTROL, .share = kShareAll});
  PACL dacl = nullptr;
  wil::unique_hlocal_security_descriptor descriptor;
  if (!file ||
      GetSecurityInfo(file->get(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                      &dacl, nullptr, descriptor.put()) != ERROR_SUCCESS ||
      !descriptor || !TakeOver(descriptor.get(), dacl, user)) {
    return {};
  }
  return descriptor;
}

}  // namespace

Result<wil::unique_hlocal_security_descriptor> RestrictedDescriptorFor(HANDLE folder,
                                                                       std::wstring_view name,
                                                                       const std::wstring& path) {
  if (KeepsNoAccessLists(folder)) {
    return {};
  }
  const Result<ProcessUser> user = ProcessUser::Query();
  if (!user) {
    return std::unexpected(user.error());
  }
  if (wil::unique_hlocal_security_descriptor narrow =
          NarrowDescriptorOf(folder, name, path, user->sid())) {
    return narrow;
  }
  wil::unique_hlocal_string sid;
  if (ConvertSidToStringSidW(user->sid(), sid.put()) == 0 || !sid) {
    return std::unexpected(SecurityError(L"ConvertSidToStringSidW"));
  }
  const std::wstring text = std::format(L"D:P(A;;FA;;;{})(A;;FA;;;BA)(A;;FA;;;SY){}", sid.get(),
                                        OnServer(folder) ? L"(A;;FA;;;OW)" : L"");
  wil::unique_hlocal_security_descriptor descriptor;
  if (ConvertStringSecurityDescriptorToSecurityDescriptorW(text.c_str(), SDDL_REVISION_1,
                                                           descriptor.put(), nullptr) == 0) {
    return std::unexpected(SecurityError(std::format(L"security descriptor {}", text)));
  }
  return descriptor;
}

}  // namespace qi::native::detail
