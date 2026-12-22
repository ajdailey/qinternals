#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/values.h"

namespace qi::snapshot {

// Percent of the processors' time: total is busy (not idle), kernel excludes idle, interrupt is
// DPC and interrupt time. An idle delta above the kernel delta counts as all kernel time idle.
struct CpuUsage {
  double total_percent = 0;
  double kernel_percent = 0;
  // nullopt without the processor counters, when they did not advance between the two snapshots
  // (no clock tick in between) or when the processor count changed; 0 when they advanced with no
  // DPC or interrupt time. nullopt when the DPC and interrupt delta exceeds the processors'
  // elapsed delta (system) or the processor's kernel delta (a processor_usage entry), so neither
  // figure exceeds 100.
  std::optional<double> interrupt_percent;

  friend bool operator==(const CpuUsage&, const CpuUsage&) = default;
};

struct IoRates {
  std::uint64_t read_bytes_per_second = 0;
  std::uint64_t write_bytes_per_second = 0;
  std::uint64_t other_bytes_per_second = 0;

  friend bool operator==(const IoRates&, const IoRates&) = default;
};

// System counters at one instant. GPU, paging lists and devices join with the System
// Information window.
struct SystemSnapshot {
  std::chrono::steady_clock::time_point taken;
  std::uint32_t logical_processors = 1;  // Every processor group.
  Result<native::SystemTimes> times;     // GetSystemTimes.
  // The calling thread's processor group only, as the system returns it.
  Result<std::vector<native::ProcessorCounters>> processors;
  Result<native::PerformanceCounters> memory;  // GetPerformanceInfo.
  Result<native::IoCounters> io;
  Result<std::vector<native::DiskReading>> disks;        // Each physical disk.
  Result<std::vector<native::AdapterReading>> adapters;  // Each network interface.
  // Deltas against the previous snapshot; nullopt on the first, or when either lacks the input.
  // A processor whose times did not advance between the two has a nullopt entry. A time that moved
  // back by at most one clock tick per processor it sums reads as no change; a larger move leaves
  // the figure nullopt.
  std::optional<CpuUsage> cpu;
  std::optional<std::vector<std::optional<CpuUsage>>> processor_usage;
  std::optional<IoRates> io_rates;
  // The mean active time of the disks read in both (DiskActivePercent); nullopt with none.
  std::optional<double> disk_active_percent;
  // Bytes per second sent and received by the hardware adapters (NetworkBytesPerSecond).
  std::optional<std::uint64_t> network_bytes_per_second;
};

}  // namespace qi::snapshot
