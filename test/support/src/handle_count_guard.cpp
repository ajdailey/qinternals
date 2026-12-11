#include "qi/test_support/handle_count_guard.h"

#include <windows.h>

namespace qi::test_support {
namespace {

[[nodiscard]] std::optional<std::int64_t> HandleCount() noexcept {
  DWORD count = 0;
  if (GetProcessHandleCount(GetCurrentProcess(), &count) == 0) {
    return std::nullopt;
  }
  return count;
}

}  // namespace

HandleCountGuard::HandleCountGuard() noexcept : start_(HandleCount()) {}

std::optional<std::int64_t> HandleCountGuard::Delta() const noexcept {
  const std::optional<std::int64_t> now = HandleCount();
  if (!start_ || !now) {
    return std::nullopt;
  }
  return *now - *start_;
}

}  // namespace qi::test_support
