#pragma once

#include <cstdint>

namespace qi::native {

// The query performance counter, which ETW time stamps use, and the system time at one of its
// values.
struct PerformanceClock {
  std::int64_t frequency = 1;     // Counts per second (QueryPerformanceFrequency).
  std::int64_t counter = 0;       // A counter value,
  std::uint64_t system_time = 0;  // and the FILETIME (UTC) read beside it.
};

[[nodiscard]] PerformanceClock QueryPerformanceClock() noexcept;

// QueryPerformanceCounter.
[[nodiscard]] std::int64_t PerformanceCounterNow() noexcept;

}  // namespace qi::native
