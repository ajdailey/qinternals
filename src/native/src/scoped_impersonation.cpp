#include "qi/native/scoped_impersonation.h"

#include <windows.h>

#include <exception>
#include <expected>
#include <utility>

namespace qi::native {

Result<ScopedImpersonation> ScopedImpersonation::Self() {
  if (ImpersonateSelf(SecurityImpersonation) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"ImpersonateSelf(SecurityImpersonation)"));
  }
  return ScopedImpersonation(GetCurrentThreadId());
}

ScopedImpersonation::ScopedImpersonation(std::uint32_t thread_id) noexcept
    : thread_id_(thread_id) {}

ScopedImpersonation::ScopedImpersonation(ScopedImpersonation&& other) noexcept
    : thread_id_(std::exchange(other.thread_id_, 0)) {}

ScopedImpersonation& ScopedImpersonation::operator=(ScopedImpersonation&& other) noexcept {
  if (this != &other) {
    ScopedImpersonation old(std::move(*this));
    thread_id_ = std::exchange(other.thread_id_, 0);
  }
  return *this;
}

ScopedImpersonation::~ScopedImpersonation() {
  if (thread_id_ == 0) {
    return;
  }
  // RevertToSelf acts on the calling thread: from any other thread it would end the wrong
  // thread's impersonation and leave this one impersonating.
  if (thread_id_ != GetCurrentThreadId()) {
    std::terminate();
  }
  // A thread that cannot revert keeps running with the copied token, which grants nothing the
  // process token lacks.
  static_cast<void>(RevertToSelf());
}

}  // namespace qi::native
