#include "qi/native/scoped_privilege.h"

#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <cstring>
#include <expected>
#include <format>
#include <span>
#include <utility>
#include <vector>

namespace qi::native {
namespace {

[[nodiscard]] const wchar_t* PrivilegeName(Privilege privilege) noexcept {
  switch (privilege) {
    case Privilege::kDebug:
      return SE_DEBUG_NAME;
    case Privilege::kIncreaseWorkingSet:
      return SE_INC_WORKING_SET_NAME;
  }
  return L"";  // Reached only by a value outside the enumerators.
}

// The calling thread's impersonation token, or the process token when the thread does not
// impersonate, opened to adjust privileges.
[[nodiscard]] Result<wil::unique_handle> OpenEffectiveToken() {
  constexpr DWORD kAccess = TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY;
  wil::unique_handle token;
  if (OpenThreadToken(GetCurrentThread(), kAccess, TRUE, token.put()) != 0) {
    return token;
  }
  const DWORD thread_error = GetLastError();
  if (thread_error != ERROR_NO_TOKEN) {
    return std::unexpected(Error::Win32(thread_error, L"OpenThreadToken"));
  }
  if (OpenProcessToken(GetCurrentProcess(), kAccess, token.put()) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"OpenProcessToken"));
  }
  return token;
}

}  // namespace

Result<PrivilegeState> QueryPrivilegeState(Privilege privilege) {
  const wchar_t* name = PrivilegeName(privilege);
  LUID luid{};
  if (LookupPrivilegeValueW(nullptr, name, &luid) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"LookupPrivilegeValueW({})", name)));
  }
  wil::unique_handle token;
  if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put()) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"OpenProcessToken(TOKEN_QUERY)"));
  }
  DWORD size = 0;
  static_cast<void>(GetTokenInformation(token.get(), TokenPrivileges, nullptr, 0, &size));
  std::vector<std::byte> buffer(size);
  if (size < sizeof(DWORD) ||
      GetTokenInformation(token.get(), TokenPrivileges, buffer.data(), size, &size) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"GetTokenInformation(TokenPrivileges)"));
  }
  DWORD count = 0;
  std::memcpy(&count, buffer.data(), sizeof(count));
  for (DWORD i = 0; i < count; ++i) {
    const std::size_t offset =
        offsetof(TOKEN_PRIVILEGES, Privileges) + std::size_t{i} * sizeof(LUID_AND_ATTRIBUTES);
    if (offset + sizeof(LUID_AND_ATTRIBUTES) > buffer.size()) {
      break;
    }
    LUID_AND_ATTRIBUTES entry{};
    std::memcpy(&entry, std::span(buffer).subspan(offset).data(), sizeof(entry));
    if (entry.Luid.LowPart == luid.LowPart && entry.Luid.HighPart == luid.HighPart) {
      return (entry.Attributes & SE_PRIVILEGE_ENABLED) != 0 ? PrivilegeState::kEnabled
                                                            : PrivilegeState::kDisabled;
    }
  }
  return PrivilegeState::kNotHeld;
}

// The adjusted token and the privilege's state before Enable. AdjustTokenPrivileges reports only
// the privileges it changed, so `previous` is empty when the privilege was already enabled.
struct ScopedPrivilege::State {
  wil::unique_handle token;
  TOKEN_PRIVILEGES previous{};

  State() = default;
  State(const State&) = delete;
  State& operator=(const State&) = delete;
  State(State&&) = delete;
  State& operator=(State&&) = delete;

  ~State() {
    if (token && previous.PrivilegeCount != 0) {
      // Nothing to report from a destructor; the token keeps the privilege enabled on failure.
      static_cast<void>(AdjustTokenPrivileges(token.get(), FALSE, &previous, 0, nullptr, nullptr));
    }
  }
};

Result<ScopedPrivilege> ScopedPrivilege::Enable(Privilege privilege) {
  return EnableByName(PrivilegeName(privilege));
}

Result<ScopedPrivilege> ScopedPrivilege::EnableByName(const wchar_t* name) {
  LUID luid{};
  if (LookupPrivilegeValueW(nullptr, name, &luid) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"LookupPrivilegeValueW({})", name)));
  }
  Result<wil::unique_handle> token = OpenEffectiveToken();
  if (!token) {
    return std::unexpected(token.error());
  }
  auto state = std::make_unique<State>();
  state->token = *std::move(token);
  TOKEN_PRIVILEGES enable{};
  enable.PrivilegeCount = 1;
  enable.Privileges[0] = LUID_AND_ATTRIBUTES{.Luid = luid, .Attributes = SE_PRIVILEGE_ENABLED};
  DWORD size = 0;
  const BOOL adjusted = AdjustTokenPrivileges(state->token.get(), FALSE, &enable,
                                              sizeof(state->previous), &state->previous, &size);
  // AdjustTokenPrivileges succeeds with ERROR_NOT_ALL_ASSIGNED when the token lacks the privilege.
  const DWORD error = GetLastError();
  if (adjusted == 0 || error != ERROR_SUCCESS) {
    state->previous.PrivilegeCount = 0;
    return std::unexpected(Error::Win32(error, std::format(L"AdjustTokenPrivileges({})", name)));
  }
  return ScopedPrivilege(std::move(state));
}

ScopedPrivilege::ScopedPrivilege(std::unique_ptr<State> state) noexcept
    : state_(std::move(state)) {}
ScopedPrivilege::ScopedPrivilege(ScopedPrivilege&& other) noexcept = default;
ScopedPrivilege& ScopedPrivilege::operator=(ScopedPrivilege&& other) noexcept = default;
ScopedPrivilege::~ScopedPrivilege() = default;

}  // namespace qi::native
