#pragma once

#include <cstdint>
#include <memory>

#include "qi/common/expected.h"

namespace qi::native {

enum class Privilege : std::uint8_t {
  kDebug,               // SeDebugPrivilege
  kIncreaseWorkingSet,  // SeIncreaseWorkingSetPrivilege
};

enum class PrivilegeState : std::uint8_t {
  kNotHeld,   // The token does not hold the privilege.
  kDisabled,  // Held, not enabled.
  kEnabled,
};

// The privilege's state in the process token.
[[nodiscard]] Result<PrivilegeState> QueryPrivilegeState(Privilege privilege);

namespace detail {
struct PrivilegeAccess;
}  // namespace detail

// A privilege enabled for the life of the object. Enable adjusts the calling thread's
// impersonation token when the thread impersonates, otherwise the process token; the destructor
// restores the privilege's previous state in that same token, on any thread. A privilege that
// was already enabled stays enabled.
//
// Scopes in one token must end in reverse order of creation: each restores the state it found,
// so an outer scope that ends first disables the privilege under an inner one. The process token
// has one scope per privilege, held by the program's entry point for the process life
// (SeDebugPrivilege). A narrower scope runs inside a ScopedImpersonation, which gives its thread
// a token of its own.
class ScopedPrivilege {
 public:
  // Fails with ERROR_NOT_ALL_ASSIGNED when the token does not hold the privilege (SeDebug in a
  // token that is not elevated), or with the error of the token call.
  [[nodiscard]] static Result<ScopedPrivilege> Enable(Privilege privilege);

  ScopedPrivilege(ScopedPrivilege&& other) noexcept;
  ScopedPrivilege& operator=(ScopedPrivilege&& other) noexcept;
  ScopedPrivilege(const ScopedPrivilege&) = delete;
  ScopedPrivilege& operator=(const ScopedPrivilege&) = delete;
  ~ScopedPrivilege();

 private:
  friend struct detail::PrivilegeAccess;
  struct State;
  [[nodiscard]] static Result<ScopedPrivilege> EnableByName(const wchar_t* name);
  explicit ScopedPrivilege(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

}  // namespace qi::native
