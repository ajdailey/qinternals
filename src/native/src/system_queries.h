#pragma once

#include <cstddef>
#include <cstdint>

#include "layouts/system_information.h"
#include "qi/common/expected.h"
#include "qi/native/processes.h"

namespace qi::native {

// SYSTEM_PERFORMANCE_INFORMATION.CommitLimit, in pages: the system_performance probe compares it
// with GetPerformanceInfo's.
[[nodiscard]] Result<std::uint32_t> QueryCommitLimitPages();

// QuerySystemProcesses through `offsets` instead of this build's row: the probe and the planted
// rows of the native-access tests.
[[nodiscard]] Result<SystemProcessList> QuerySystemProcessesWith(
    const layouts::SystemProcessOffsets& offsets, std::size_t initial_buffer);

}  // namespace qi::native
