#pragma once

#include <cstdint>
#include <optional>

namespace qi::test_support {

// Records this process's GDI and USER object counts (GetGuiResources) at construction. A GUI test
// asserts both deltas are 0 after closing its windows. A ui library: core test executables
// cannot link it, so it never adds a user32 import to them.
class GdiUserCountGuard {
 public:
  GdiUserCountGuard() noexcept;

  // The count now minus the count at construction; nullopt when a count fails.
  [[nodiscard]] std::optional<std::int64_t> GdiDelta() const noexcept;
  [[nodiscard]] std::optional<std::int64_t> UserDelta() const noexcept;

 private:
  std::optional<std::int64_t> gdi_start_;
  std::optional<std::int64_t> user_start_;
};

}  // namespace qi::test_support
