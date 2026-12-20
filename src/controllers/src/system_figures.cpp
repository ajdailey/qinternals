#include "system_figures.h"

#include <algorithm>
#include <cstdint>
#include <optional>

#include "qi/native/values.h"
#include "qi/snapshot/system_snapshot.h"

namespace qi::controllers::detail {
namespace {

constexpr double kPercent = 100.0;

[[nodiscard]] SystemFigure Ratio(std::uint64_t part, std::uint64_t whole) {
  if (whole == 0) {
    return {};
  }
  return {.percent = kPercent * static_cast<double>(part) / static_cast<double>(whole),
          .error = {}};
}

}  // namespace

SystemFigure CpuOf(const snapshot::SystemSnapshot& system) {
  if (!system.times) {
    return {.percent = std::nullopt, .error = system.times.error().ToString()};
  }
  return {.percent = system.cpu ? std::optional(system.cpu->total_percent) : std::nullopt,
          .error = {}};
}

SystemFigure CommitOf(const snapshot::SystemSnapshot& system) {
  if (!system.memory) {
    return {.percent = std::nullopt, .error = system.memory.error().ToString()};
  }
  return Ratio(system.memory->commit_total, system.memory->commit_limit);
}

SystemFigure MemoryOf(const snapshot::SystemSnapshot& system) {
  if (!system.memory) {
    return {.percent = std::nullopt, .error = system.memory.error().ToString()};
  }
  const native::PerformanceCounters& memory = *system.memory;
  return Ratio(memory.physical_total - std::min(memory.physical_available, memory.physical_total),
               memory.physical_total);
}

SystemFigure DiskOf(const snapshot::SystemSnapshot& system) {
  if (!system.disks) {
    return {.percent = std::nullopt, .error = system.disks.error().ToString()};
  }
  return {.percent = system.disk_active_percent, .error = {}};
}

SystemRate NetworkOf(const snapshot::SystemSnapshot& system) {
  if (!system.adapters) {
    return {.bytes_per_second = std::nullopt, .error = system.adapters.error().ToString()};
  }
  return {.bytes_per_second = system.network_bytes_per_second, .error = {}};
}

}  // namespace qi::controllers::detail
