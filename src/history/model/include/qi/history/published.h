#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/system_snapshot.h"

namespace qi::history {

// The values history publishes: counter samples and slices (CounterHistory) and the latest
// snapshot pair (AmbientRefresh).

struct SystemSample {
  std::chrono::system_clock::time_point time;
  std::optional<snapshot::CpuUsage> cpu;  // nullopt on the first snapshot.
  std::optional<std::uint64_t> commit_bytes;
  std::optional<std::uint64_t> physical_used_bytes;
  std::optional<snapshot::IoRates> io;

  friend bool operator==(const SystemSample&, const SystemSample&) = default;
};

struct CpuSample {
  float total_percent = 0;
  float kernel_percent = 0;
  bool known = false;  // False on the first snapshot, or when the processor did not advance.

  friend bool operator==(const CpuSample&, const CpuSample&) = default;
};

// Sizes in KiB, saturated at 4 TiB.
struct ProcessSample {
  float cpu_percent = 0;
  std::uint32_t io_kib_per_second = 0;
  std::uint32_t private_kib = 0;
  std::uint32_t working_set_kib = 0;
  // False on the process's first snapshot, or without the counters: cpu and io read 0.
  bool deltas_known = false;
  // False when the process list had no private bytes or working set: both read 0.
  bool memory_known = false;

  friend bool operator==(const ProcessSample&, const ProcessSample&) = default;
};

// Immutable copies, oldest first. The last sample is tick `last_tick`; the one before it tick
// last_tick - 1, and so on: every Append adds one sample to every ring it covers.
struct SystemSlice {
  std::uint64_t last_tick = 0;
  std::vector<SystemSample> samples;
  // One ring per processor of the counters' group; empty without the processor counters. A
  // change in the processor count restarts them.
  std::vector<std::vector<CpuSample>> processors;
};

struct ProcessSlice {
  std::uint64_t last_tick = 0;
  std::vector<ProcessSample> samples;
};

// The latest snapshots the ambient task published; null before its first run.
struct Latest {
  std::shared_ptr<const snapshot::ProcessSnapshot> processes;
  std::shared_ptr<const snapshot::SystemSnapshot> system;
  std::uint64_t ticks = 0;  // Completed runs.
};

}  // namespace qi::history
