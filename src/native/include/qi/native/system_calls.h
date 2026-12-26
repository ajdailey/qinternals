#pragma once

#include <functional>

#include "qi/common/expected.h"

namespace qi::native {

// Who makes the system calls that another program can hold up: one that reads a program's memory
// waits for a page as long as the page's provider does not answer. A function that takes this makes
// each such call through Run, so its caller can put a deadline on them (workers::ProcessReads).
class SystemCalls {
 public:
  SystemCalls() = default;
  SystemCalls(const SystemCalls&) = delete;
  SystemCalls& operator=(const SystemCalls&) = delete;
  SystemCalls(SystemCalls&&) = delete;
  SystemCalls& operator=(SystemCalls&&) = delete;
  virtual ~SystemCalls() = default;

  // Runs `call`: the system call alone, which must not throw, allocate or take a lock. It writes to
  // the heap or to its own thread's stack, never to a caller's on another thread: a call that is
  // given up can still write. Fails, and does not run it, once no more calls may be made.
  [[nodiscard]] virtual Result<void> Run(const std::function<void()>& call) const = 0;
};

// Makes each call on the calling thread, without a deadline: for this process, a child it made and
// tests.
class DirectCalls final : public SystemCalls {
 public:
  [[nodiscard]] Result<void> Run(const std::function<void()>& call) const override {
    call();
    return {};
  }
};

}  // namespace qi::native
