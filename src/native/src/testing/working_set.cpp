#include "qi/native/testing/working_set.h"

#include <windows.h>
// psapi.h needs windows.h first.
#include <psapi.h>

#include <cstddef>

namespace qi::native::testing {

std::size_t WorkingSetBytes() noexcept {
  PROCESS_MEMORY_COUNTERS counters{};
  return K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)) != FALSE
             ? counters.WorkingSetSize
             : 0;
}

}  // namespace qi::native::testing
