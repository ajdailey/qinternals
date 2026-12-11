#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>

#include "qi/native/processes.h"
#include "qi/snapshot/sources.h"
#include "qi/snapshot/system_snapshot.h"

namespace qi::snapshot {

// Usage between two GetSystemTimes readings summed over `processors`, with the backward-move and
// idle rules of SystemSnapshot (system_snapshot.h); nullopt when kernel plus user did not advance
// or a time moved back by more than `processors` clock ticks.
[[nodiscard]] std::optional<CpuUsage> SystemCpuUsage(const native::SystemTimes& before,
                                                     const native::SystemTimes& now,
                                                     std::uint32_t processors);

// Takes system snapshots with deltas against the previous one. Take runs one call at a time.
class SystemSnapshotter {
 public:
  SystemSnapshotter(std::unique_ptr<ProcessorSource> processors,
                    std::unique_ptr<SystemIoSource> io);

  [[nodiscard]] std::shared_ptr<const SystemSnapshot> Take(const std::stop_token& stop);

 private:
  std::unique_ptr<ProcessorSource> processors_;
  std::unique_ptr<SystemIoSource> io_;
  std::shared_ptr<const SystemSnapshot> previous_;
};

}  // namespace qi::snapshot
