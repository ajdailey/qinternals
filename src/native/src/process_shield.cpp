#include "process_shield.h"

#include <wil/resource.h>
#include <windows.h>
// sddl.h needs windows.h first.
#include <sddl.h>

#include <cstddef>
#include <expected>
#include <format>
#include <string>
#include <vector>

#include "low_token.h"
#include "qi/native/elevation.h"

namespace qi::native {
namespace {

// The access to an elevated process its desktop's programs keep.
constexpr DWORD kFromTheDesktop = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;

[[nodiscard]] Result<void> SetSecurity(HANDLE object, SECURITY_INFORMATION part,
                                       const std::wstring& sddl) {
  wil::unique_hlocal_security_descriptor descriptor;
  if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                           descriptor.put(), nullptr) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"security descriptor of this process"));
  }
  if (SetKernelObjectSecurity(object, part, descriptor.get()) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"SetKernelObjectSecurity(this process)"));
  }
  return {};
}

// The SID of the token's logon session, which the desktop's programs share; empty when it has none.
[[nodiscard]] Result<std::wstring> LogonSid(HANDLE token) {
  DWORD size = 0;
  static_cast<void>(GetTokenInformation(token, TokenLogonSid, nullptr, 0, &size));
  const DWORD sizing = GetLastError();
  if (sizing == ERROR_NOT_FOUND) {
    return std::wstring();
  }
  if (sizing != ERROR_INSUFFICIENT_BUFFER || size < sizeof(TOKEN_GROUPS)) {
    return std::unexpected(Error::Win32(sizing, L"GetTokenInformation(TokenLogonSid)"));
  }
  // TOKEN_GROUPS holds a pointer: the buffer is pointer-aligned.
  std::vector<void*> buffer((size + sizeof(void*) - 1) / sizeof(void*));
  if (GetTokenInformation(token, TokenLogonSid, static_cast<void*>(buffer.data()), size, &size) ==
      FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"GetTokenInformation(TokenLogonSid)"));
  }
  const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(buffer.data());
  if (groups->GroupCount == 0) {
    return std::wstring();
  }
  wil::unique_hlocal_string text;
  if (ConvertSidToStringSidW(std::data(groups->Groups)->Sid, text.put()) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"ConvertSidToStringSidW"));
  }
  return std::wstring(text.get());
}

// Refuses writing, reading and executing from below `integrity`: ending a process, its basic facts
// and copying a token are execute rights, which the default label leaves open.
[[nodiscard]] std::wstring LabelAgainstLower(DWORD integrity) {
  return std::format(L"S:(ML;;NWNRNX;;;S-1-16-{})", integrity);
}

}  // namespace

Result<void> ShieldThisProcess() {
  const Result<wil::unique_handle> token = OpenOwnToken(TOKEN_QUERY | READ_CONTROL | WRITE_OWNER);
  if (!token) {
    return std::unexpected(token.error());
  }
  const Result<DWORD> integrity = IntegrityOf(token->get());
  if (!integrity) {
    return std::unexpected(integrity.error());
  }
  const std::wstring label = LabelAgainstLower(*integrity);
  if (Result<void> set = SetSecurity(token->get(), LABEL_SECURITY_INFORMATION, label); !set) {
    return set;
  }
  const Result<Elevation> elevation = QueryElevation();
  if (!elevation) {
    return std::unexpected(elevation.error());
  }
  if (!elevation->elevated) {
    return SetSecurity(GetCurrentProcess(), LABEL_SECURITY_INFORMATION, label);
  }
  // Not the label: it would also refuse the desktop's own programs, which run below an elevated
  // process. The access list names no user, since the helper's token has the user too; OW keeps the
  // owner from changing the list.
  const Result<std::wstring> logon = LogonSid(token->get());
  if (!logon) {
    return std::unexpected(logon.error());
  }
  std::wstring list = L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;RC;;;OW)";
  if (!logon->empty()) {
    list.append(std::format(L"(A;;0x{:X};;;{})", kFromTheDesktop, *logon));
  }
  return SetSecurity(GetCurrentProcess(), DACL_SECURITY_INFORMATION, list);
}

}  // namespace qi::native
