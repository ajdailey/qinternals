#pragma once

#include <cstdint>

namespace qi::native::testing {

// The processor cycles the calling thread has run (QueryThreadCycleTime), which stand still while
// it is preempted. Their rate is the processor's: calibrate it against a clock.
[[nodiscard]] std::uint64_t ThreadCycles() noexcept;

}  // namespace qi::native::testing
