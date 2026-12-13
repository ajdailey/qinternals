#include "token_info.h"

#include <wil/resource.h>
#include <windows.h>
// sddl.h needs windows.h first.
#include <sddl.h>

#include <cstring>
#include <expected>
#include <vector>

namespace qi::native {

Result<UserSid> ReadTokenUser(HANDLE token) {
  DWORD size = 0;
  static_cast<void>(GetTokenInformation(token, TokenUser, nullptr, 0, &size));
  const DWORD sizing = GetLastError();
  if (sizing != ERROR_INSUFFICIENT_BUFFER || size < sizeof(TOKEN_USER)) {
    return std::unexpected(Error::Win32(sizing, L"GetTokenInformation(TokenUser)"));
  }
  // TOKEN_USER holds a pointer: the buffer is pointer-aligned.
  std::vector<void*> buffer((size + sizeof(void*) - 1) / sizeof(void*));
  if (GetTokenInformation(token, TokenUser, static_cast<void*>(buffer.data()), size, &size) ==
      FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"GetTokenInformation(TokenUser)"));
  }
  const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
  PSID const sid = user->User.Sid;
  if (sid == nullptr || IsValidSid(sid) == FALSE) {
    return std::unexpected(Error::Win32(ERROR_INVALID_SID, L"GetTokenInformation(TokenUser)"));
  }
  const DWORD length = GetLengthSid(sid);
  UserSid result;
  result.binary.resize(length);
  std::memcpy(result.binary.data(), sid, length);
  wil::unique_hlocal_string text;
  if (ConvertSidToStringSidW(sid, text.put()) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"ConvertSidToStringSidW"));
  }
  result.text = text.get();
  return result;
}

}  // namespace qi::native
