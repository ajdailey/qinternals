#pragma once

#include <chrono>
#include <cstdint>
#include <ratio>

namespace qi::native {

// The query performance counter, which ETW time stamps use, and the system time at one of its
// values.
struct PerformanceClock {
  std::int64_t frequency = 1;     // Counts per second (QueryPerformanceFrequency).
  std::int64_t counter = 0;       // A counter value,
  std::uint64_t system_time = 0;  // and the FILETIME (UTC) read beside it.
};

[[nodiscard]] PerformanceClock QueryPerformanceClock() noexcept;

inline constexpr std::int64_t kAwakeTicksPerSecond = 10'000'000;
using AwakeTime = std::chrono::duration<std::int64_t, std::ratio<1, kAwakeTicksPerSecond>>;

// How long the computer has run since its start, without its sleep: the clock of a bound on what
// another process does.
[[nodiscard]] AwakeTime AwakeNow() noexcept;

// QueryPerformanceCounter.
[[nodiscard]] std::int64_t PerformanceCounterNow() noexcept;

}  // namespace qi::native
