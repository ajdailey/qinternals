#include "qi/native/testing/thread_cycles.h"

#include <windows.h>

#include <cstdint>

namespace qi::native::testing {

std::uint64_t ThreadCycles() noexcept {
  ULONG64 cycles = 0;
  return QueryThreadCycleTime(GetCurrentThread(), &cycles) != FALSE ? cycles : 0;
}

}  // namespace qi::native::testing
