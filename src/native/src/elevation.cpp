#include "qi/native/elevation.h"

#include <wil/resource.h>
#include <windows.h>

#include <expected>

namespace qi::native {

Result<Elevation> QueryElevation() {
  wil::unique_handle token;
  if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put()) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"OpenProcessToken(TOKEN_QUERY)"));
  }
  TOKEN_ELEVATION elevation{};
  DWORD size = 0;
  if (GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &size) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"GetTokenInformation(TokenElevation)"));
  }
  TOKEN_ELEVATION_TYPE type = TokenElevationTypeDefault;
  if (GetTokenInformation(token.get(), TokenElevationType, &type, sizeof(type), &size) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"GetTokenInformation(TokenElevationType)"));
  }
  Elevation result{.elevated = elevation.TokenIsElevated != 0};
  switch (type) {
    case TokenElevationTypeDefault:
      result.type = ElevationType::kDefault;
      break;
    case TokenElevationTypeFull:
      result.type = ElevationType::kFull;
      break;
    case TokenElevationTypeLimited:
      result.type = ElevationType::kLimited;
      break;
  }
  return result;
}

}  // namespace qi::native
