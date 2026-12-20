#pragma once

#include "qi/controllers/processes_controller.h"
#include "qi/snapshot/system_snapshot.h"

namespace qi::controllers::detail {

// The figures of `system`: unknown with no error while its delta or denominator is missing, the
// read's error when the read failed.
[[nodiscard]] SystemFigure CpuOf(const snapshot::SystemSnapshot& system);
[[nodiscard]] SystemFigure CommitOf(const snapshot::SystemSnapshot& system);
// Physical memory in use (physical_total - physical_available) over physical_total.
[[nodiscard]] SystemFigure MemoryOf(const snapshot::SystemSnapshot& system);
[[nodiscard]] SystemFigure DiskOf(const snapshot::SystemSnapshot& system);
[[nodiscard]] SystemRate NetworkOf(const snapshot::SystemSnapshot& system);

}  // namespace qi::controllers::detail
