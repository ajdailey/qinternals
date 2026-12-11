#pragma once

#include <cstdint>
#include <optional>

namespace qi::test_support {

// Records this process's kernel handle count (GetProcessHandleCount) at construction. A test
// asserts EXPECT_EQ(guard.Delta(), 0) after releasing what it opened. Code that caches a
// handle on first use (an RPC binding, a loaded library) needs one call before the guard.
class HandleCountGuard {
 public:
  HandleCountGuard() noexcept;

  // The count now minus the count at construction; nullopt when a count fails.
  [[nodiscard]] std::optional<std::int64_t> Delta() const noexcept;

 private:
  std::optional<std::int64_t> start_;
};

}  // namespace qi::test_support
