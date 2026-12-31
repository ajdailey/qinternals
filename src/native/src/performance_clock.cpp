#include "qi/native/performance_clock.h"

#include <windows.h>

#include <cstdint>

namespace qi::native {

std::int64_t PerformanceCounterNow() noexcept {
  LARGE_INTEGER counter{};
  static_cast<void>(QueryPerformanceCounter(&counter));  // Documented never to fail.
  return counter.QuadPart;
}

AwakeTime AwakeNow() noexcept {
  ULONGLONG time = 0;
  static_cast<void>(QueryUnbiasedInterruptTime(&time));  // Fails only without a place for it.
  return AwakeTime(static_cast<std::int64_t>(time));
}

PerformanceClock QueryPerformanceClock() noexcept {
  constexpr unsigned kHighShift = 32;
  LARGE_INTEGER frequency{};
  static_cast<void>(QueryPerformanceFrequency(&frequency));
  const std::int64_t counter = PerformanceCounterNow();
  FILETIME now{};
  GetSystemTimePreciseAsFileTime(&now);
  return {.frequency = frequency.QuadPart > 0 ? frequency.QuadPart : 1,
          .counter = counter,
          .system_time = (std::uint64_t{now.dwHighDateTime} << kHighShift) | now.dwLowDateTime};
}

}  // namespace qi::native
