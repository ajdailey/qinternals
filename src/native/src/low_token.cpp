#include "low_token.h"

#include <array>
#include <cstddef>
#include <expected>
#include <span>
#include <vector>

namespace qi::native {
namespace {

struct KnownSid {
  alignas(DWORD) std::array<std::byte, SECURITY_MAX_SID_SIZE> bytes{};

  [[nodiscard]] PSID get() noexcept { return static_cast<PSID>(bytes.data()); }
};

[[nodiscard]] Result<KnownSid> MakeKnownSid(WELL_KNOWN_SID_TYPE type) {
  KnownSid sid;
  auto size = static_cast<DWORD>(sid.bytes.size());
  if (CreateWellKnownSid(type, nullptr, sid.get(), &size) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"CreateWellKnownSid"));
  }
  return sid;
}

}  // namespace

Result<wil::unique_handle> OpenOwnToken(DWORD access) {
  wil::unique_handle token;
  if (OpenProcessToken(GetCurrentProcess(), access, token.put()) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"OpenProcessToken"));
  }
  return token;
}

Result<DWORD> IntegrityOf(HANDLE token) {
  // TOKEN_MANDATORY_LABEL holds a pointer to the SID behind it: pointer-aligned.
  std::array<void*, (sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE) / sizeof(void*) + 1>
      buffer{};
  DWORD size = 0;
  if (GetTokenInformation(token, TokenIntegrityLevel, static_cast<void*>(buffer.data()),
                          static_cast<DWORD>(sizeof(buffer)), &size) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"GetTokenInformation(TokenIntegrityLevel)"));
  }
  const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data());
  PSID const sid = label->Label.Sid;
  if (IsValidSid(sid) == FALSE || *GetSidSubAuthorityCount(sid) == 0) {
    return std::unexpected(Error::Win32(ERROR_INVALID_SID, L"token integrity level"));
  }
  return *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - DWORD{1});
}

Result<wil::unique_handle> MakeLowToken() {
  const Result<wil::unique_handle> own =
      OpenOwnToken(TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT);
  if (!own) {
    return std::unexpected(own.error());
  }
  Result<KnownSid> administrators = MakeKnownSid(WinBuiltinAdministratorsSid);
  if (!administrators) {
    return std::unexpected(administrators.error());
  }
  Result<KnownSid> low = MakeKnownSid(WinLowLabelSid);
  if (!low) {
    return std::unexpected(low.error());
  }
  SID_AND_ATTRIBUTES denials{.Sid = administrators->get(), .Attributes = 0};
  wil::unique_handle token;
  if (CreateRestrictedToken(own->get(), DISABLE_MAX_PRIVILEGE, 1, &denials, 0, nullptr, 0, nullptr,
                            token.put()) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"CreateRestrictedToken"));
  }
  TOKEN_MANDATORY_LABEL label{.Label = {.Sid = low->get(), .Attributes = SE_GROUP_INTEGRITY}};
  if (SetTokenInformation(token.get(), TokenIntegrityLevel, &label,
                          static_cast<DWORD>(sizeof(label)) + GetLengthSid(low->get())) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"SetTokenInformation(TokenIntegrityLevel)"));
  }
  return token;
}

}  // namespace qi::native
