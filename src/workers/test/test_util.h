#pragma once

#include <chrono>
#include <thread>

#include "qi/workers/operation.h"

namespace qi::workers::test_util {

inline constexpr std::chrono::milliseconds kDefaultWait{5000};

// Polls `done` until it returns true or `bound` passes; returns its last value.
template <typename Condition>
[[nodiscard]] bool WaitUntil(Condition done, std::chrono::milliseconds bound = kDefaultWait) {
  const auto deadline = std::chrono::steady_clock::now() + bound;
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return done();
    }
    std::this_thread::yield();
  }
  return true;
}

// Waits until `operation` has left kQueued and kRunning.
[[nodiscard]] inline bool WaitFinished(const OperationHandle& operation) {
  return WaitUntil([&operation] {
    const OperationStatus status = operation.status();
    return status != OperationStatus::kQueued && status != OperationStatus::kRunning;
  });
}

}  // namespace qi::workers::test_util
