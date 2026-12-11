#pragma once

#include <cstdint>

#include "qi/common/expected.h"

namespace qi::native {

// The calling thread impersonating a copy of the process token (ImpersonateSelf,
// SecurityImpersonation) for the life of the object, so a ScopedPrivilege inside it changes
// that thread only. The destructor reverts the thread to the process token (RevertToSelf).
// Destroy it on the thread that created it: destruction on another thread terminates the
// process. Do not nest: the inner object's revert ends the outer impersonation too.
class ScopedImpersonation {
 public:
  [[nodiscard]] static Result<ScopedImpersonation> Self();

  ScopedImpersonation(ScopedImpersonation&& other) noexcept;
  ScopedImpersonation& operator=(ScopedImpersonation&& other) noexcept;
  ScopedImpersonation(const ScopedImpersonation&) = delete;
  ScopedImpersonation& operator=(const ScopedImpersonation&) = delete;
  ~ScopedImpersonation();

 private:
  explicit ScopedImpersonation(std::uint32_t thread_id) noexcept;

  // The impersonating thread; 0 once moved from.
  std::uint32_t thread_id_ = 0;
};

}  // namespace qi::native
