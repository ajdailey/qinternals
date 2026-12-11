#pragma once

#include <chrono>
#include <optional>

#include "qi/common/expected.h"
#include "qi/native/threads.h"

namespace qi::workers::test_util {

// A lock held by a test thread for at most `hold` (no bound when empty): `holding` is set once
// it holds the lock; it lets go when `release` is set, or at `hold`, then sets `timed_out`. A
// test that finished its work before the hold ended sees `timed_out` clear.
struct LockHold {
  [[nodiscard]] static Result<LockHold> Create(std::optional<std::chrono::milliseconds> hold);
  [[nodiscard]] bool TimedOut() const { return timed_out.WaitFor(std::chrono::milliseconds(0)); }

  native::KernelEvent holding;
  native::KernelEvent release;
  native::KernelEvent timed_out;
  std::optional<std::chrono::milliseconds> hold;
};

// Makes the next thread that starts in this process park in its DLL_THREAD_ATTACH TLS callback,
// which runs with the loader lock held, under `park`'s rules. One arm per call; `park` outlives
// the parked thread's wait.
void ParkNextThreadStart(const LockHold& park);
// Cancels an arm no thread start has taken.
void DisarmThreadStartPark() noexcept;

}  // namespace qi::workers::test_util
