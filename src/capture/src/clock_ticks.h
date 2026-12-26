#pragma once

#include <cstdint>

namespace qi::capture::detail {

inline constexpr std::int64_t kTicksPerSecond = 10'000'000;  // FILETIME units.

// `counts` of a clock with `frequency` counts a second, in 100 ns; no step overflows for a capture
// of any length.
[[nodiscard]] constexpr std::int64_t TicksOf(std::int64_t counts, std::int64_t frequency) noexcept {
  return ((counts / frequency) * kTicksPerSecond) +
         ((counts % frequency) * kTicksPerSecond / frequency);
}

}  // namespace qi::capture::detail
