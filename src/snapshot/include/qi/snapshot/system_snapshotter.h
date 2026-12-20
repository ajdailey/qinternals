#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <vector>

#include "qi/native/processes.h"
#include "qi/native/values.h"
#include "qi/snapshot/sources.h"
#include "qi/snapshot/system_snapshot.h"

namespace qi::snapshot {

// Usage between two GetSystemTimes readings summed over `processors`, with the backward-move and
// idle rules of SystemSnapshot (system_snapshot.h); nullopt when kernel plus user did not advance
// or a time moved back by more than `processors` clock ticks.
[[nodiscard]] std::optional<CpuUsage> SystemCpuUsage(const native::SystemTimes& before,
                                                     const native::SystemTimes& now,
                                                     std::uint32_t processors);

// The mean active time of the disks in both readings, matched by id, whose query time advanced:
// per disk 100 x (1 - idle delta / query delta), clamped to 0-100. A disk whose idle time moved
// back is left out. nullopt when no disk is left.
[[nodiscard]] std::optional<double> DiskActivePercent(
    const std::vector<native::DiskReading>& before, const std::vector<native::DiskReading>& now);

// The in plus out octets moved over `seconds` (above 0) by the interfaces in both readings,
// matched by LUID, that are up, connected, a hardware interface and not a filter layer, as `now`
// reads them. The table lists a hardware adapter once more per filter layer, and those rows are
// left out. A row whose counter moved back is left out; 0 when no row is left.
[[nodiscard]] std::uint64_t NetworkBytesPerSecond(const std::vector<native::AdapterReading>& before,
                                                  const std::vector<native::AdapterReading>& now,
                                                  double seconds);

// Takes system snapshots with deltas against the previous one. Take runs one call at a time.
class SystemSnapshotter {
 public:
  SystemSnapshotter(std::unique_ptr<ProcessorSource> processors, std::unique_ptr<SystemIoSource> io,
                    std::unique_ptr<DiskSource> disks, std::unique_ptr<AdapterSource> adapters);

  [[nodiscard]] std::shared_ptr<const SystemSnapshot> Take(const std::stop_token& stop);

 private:
  std::unique_ptr<ProcessorSource> processors_;
  std::unique_ptr<SystemIoSource> io_;
  std::unique_ptr<DiskSource> disks_;
  std::unique_ptr<AdapterSource> adapters_;
  std::shared_ptr<const SystemSnapshot> previous_;
};

}  // namespace qi::snapshot
