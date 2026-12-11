#include "qi/test_support/gdi_user_count_guard.h"

#include <windows.h>

namespace qi::test_support {
namespace {

// GetGuiResources returns 0 both on failure and for a process with no objects; only a failure
// sets the last error.
[[nodiscard]] std::optional<std::int64_t> Count(DWORD flags) noexcept {
  SetLastError(ERROR_SUCCESS);
  const DWORD count = GetGuiResources(GetCurrentProcess(), flags);
  if (count == 0 && GetLastError() != ERROR_SUCCESS) {
    return std::nullopt;
  }
  return count;
}

[[nodiscard]] std::optional<std::int64_t> Delta(DWORD flags,
                                                std::optional<std::int64_t> start) noexcept {
  const std::optional<std::int64_t> now = Count(flags);
  if (!start || !now) {
    return std::nullopt;
  }
  return *now - *start;
}

}  // namespace

GdiUserCountGuard::GdiUserCountGuard() noexcept
    : gdi_start_(Count(GR_GDIOBJECTS)), user_start_(Count(GR_USEROBJECTS)) {}

std::optional<std::int64_t> GdiUserCountGuard::GdiDelta() const noexcept {
  return Delta(GR_GDIOBJECTS, gdi_start_);
}

std::optional<std::int64_t> GdiUserCountGuard::UserDelta() const noexcept {
  return Delta(GR_USEROBJECTS, user_start_);
}

}  // namespace qi::test_support
