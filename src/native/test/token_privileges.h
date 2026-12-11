#pragma once

#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

namespace qi::native::test_util {

// Whether the privilege `name` is enabled in `token` (TOKEN_QUERY); nullopt when the token does
// not hold it or the query fails.
inline std::optional<bool> PrivilegeEnabled(HANDLE token, const wchar_t* name) {
  LUID luid{};
  if (LookupPrivilegeValueW(nullptr, name, &luid) == 0) {
    return std::nullopt;
  }
  DWORD size = 0;
  GetTokenInformation(token, TokenPrivileges, nullptr, 0, &size);
  std::vector<std::byte> buffer(size);
  if (size == 0 || GetTokenInformation(token, TokenPrivileges, buffer.data(), size, &size) == 0) {
    return std::nullopt;
  }
  DWORD count = 0;
  std::memcpy(&count, buffer.data(), sizeof(count));
  for (DWORD i = 0; i < count; ++i) {
    const std::size_t offset =
        offsetof(TOKEN_PRIVILEGES, Privileges) + std::size_t{i} * sizeof(LUID_AND_ATTRIBUTES);
    if (offset + sizeof(LUID_AND_ATTRIBUTES) > buffer.size()) {
      return std::nullopt;
    }
    LUID_AND_ATTRIBUTES entry{};
    std::memcpy(&entry, std::span(buffer).subspan(offset).data(), sizeof(entry));
    if (entry.Luid.LowPart == luid.LowPart && entry.Luid.HighPart == luid.HighPart) {
      return (entry.Attributes & SE_PRIVILEGE_ENABLED) != 0;
    }
  }
  return std::nullopt;
}

// The process token opened for TOKEN_QUERY.
inline wil::unique_handle ProcessToken() {
  wil::unique_handle token;
  OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put());
  return token;
}

// Enables or disables the privilege `name` in the process token; false when the token lacks it
// or a call fails.
inline bool SetPrivilege(const wchar_t* name, bool enabled) {
  wil::unique_handle token;
  LUID luid{};
  if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, token.put()) == 0 ||
      LookupPrivilegeValueW(nullptr, name, &luid) == 0) {
    return false;
  }
  TOKEN_PRIVILEGES change{};
  change.PrivilegeCount = 1;
  change.Privileges[0] =
      LUID_AND_ATTRIBUTES{.Luid = luid, .Attributes = enabled ? SE_PRIVILEGE_ENABLED : 0U};
  return AdjustTokenPrivileges(token.get(), FALSE, &change, 0, nullptr, nullptr) != 0 &&
         GetLastError() == ERROR_SUCCESS;
}

// The calling thread's impersonation token opened for TOKEN_QUERY; empty when the thread does not
// impersonate.
inline wil::unique_handle ThreadToken() {
  wil::unique_handle token;
  OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, token.put());
  return token;
}

}  // namespace qi::native::test_util
