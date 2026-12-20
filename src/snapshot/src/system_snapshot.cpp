#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <stop_token>
#include <utility>
#include <vector>

#include "qi/native/processes.h"
#include "qi/native/values.h"
#include "qi/snapshot/sources.h"
#include "qi/snapshot/system_snapshotter.h"

namespace qi::snapshot {
namespace {

constexpr double kPercent = 100.0;
// One default clock tick (15.625 ms) in 100 ns units.
constexpr std::uint64_t kClockTick = 156'250;

// Usage between two readings of one processor or of the system: kernel includes idle. Idle above
// kernel is clamped to kernel, with no bound: idle, kernel and user come from documented fields
// (GetSystemTimes, class 8's IdleTime, KernelTime and UserTime), and the size of the excess is
// unmeasured. An interrupt delta above the kernel delta leaves interrupt_percent nullopt: DPC and
// interrupt time are part of kernel time.
[[nodiscard]] std::optional<CpuUsage> Usage(std::uint64_t idle, std::uint64_t kernel,
                                            std::uint64_t user,
                                            std::optional<std::uint64_t> interrupt) {
  const std::uint64_t total = kernel + user;
  if (total == 0) {
    return std::nullopt;
  }
  const std::uint64_t idle_in_kernel = std::min(idle, kernel);
  const auto scale = [total](std::uint64_t part) {
    return kPercent * static_cast<double>(part) / static_cast<double>(total);
  };
  CpuUsage usage{.total_percent = scale(total - idle_in_kernel),
                 .kernel_percent = scale(kernel - idle_in_kernel),
                 .interrupt_percent = std::nullopt};
  if (interrupt && *interrupt <= kernel) {
    usage.interrupt_percent = scale(*interrupt);
  }
  return usage;
}

// later - earlier for a time summed over `processors`: 0 for a backward move of at most one clock
// tick per processor, nullopt for a larger one.
[[nodiscard]] std::optional<std::uint64_t> TimeDelta(std::uint64_t earlier, std::uint64_t later,
                                                     std::uint64_t processors) noexcept {
  if (later >= earlier) {
    return later - earlier;
  }
  if (earlier - later <= kClockTick * processors) {
    return 0;
  }
  return std::nullopt;
}

// later - earlier, or nullopt when a counter went down.
[[nodiscard]] std::optional<std::uint64_t> Delta(std::uint64_t earlier,
                                                 std::uint64_t later) noexcept {
  if (later < earlier) {
    return std::nullopt;
  }
  return later - earlier;
}

// One entry per processor; nullopt for a processor whose counters did not advance or went back by
// more than a tick.
[[nodiscard]] std::optional<std::vector<std::optional<CpuUsage>>> ProcessorUsage(
    const std::vector<native::ProcessorCounters>& before,
    const std::vector<native::ProcessorCounters>& now) {
  if (before.size() != now.size()) {
    return std::nullopt;
  }
  std::vector<std::optional<CpuUsage>> usage;
  usage.reserve(now.size());
  for (std::size_t i = 0; i < now.size(); ++i) {
    const native::ProcessorCounters& a = before.at(i);
    const native::ProcessorCounters& b = now.at(i);
    const auto idle = TimeDelta(a.idle, b.idle, 1);
    const auto kernel = TimeDelta(a.kernel, b.kernel, 1);
    const auto user = TimeDelta(a.user, b.user, 1);
    const auto interrupt = TimeDelta(a.dpc + a.interrupt, b.dpc + b.interrupt, 1);
    usage.push_back(idle && kernel && user && interrupt ? Usage(*idle, *kernel, *user, interrupt)
                                                        : std::nullopt);
  }
  return usage;
}

// DPC and interrupt time over every processor the counters cover.
[[nodiscard]] std::uint64_t InterruptTime(const std::vector<native::ProcessorCounters>& counters) {
  std::uint64_t sum = 0;
  for (const native::ProcessorCounters& processor : counters) {
    sum += processor.dpc + processor.interrupt;
  }
  return sum;
}

// Elapsed processor time over every processor the counters cover: kernel (idle included) plus
// user.
[[nodiscard]] std::uint64_t ElapsedTime(const std::vector<native::ProcessorCounters>& counters) {
  std::uint64_t sum = 0;
  for (const native::ProcessorCounters& processor : counters) {
    sum += processor.kernel + processor.user;
  }
  return sum;
}

void FillDeltas(SystemSnapshot& now, const SystemSnapshot& before) {
  if (now.times && before.times) {
    now.cpu = SystemCpuUsage(*before.times, *now.times, now.logical_processors);
  }
  if (now.processors && before.processors) {
    now.processor_usage = ProcessorUsage(*before.processors, *now.processors);
    const std::uint64_t count = now.processors->size();
    const auto interrupt =
        TimeDelta(InterruptTime(*before.processors), InterruptTime(*now.processors), count);
    // The share of the processors' elapsed time, measured by their own counters: unknown when
    // those did not advance (no clock tick between the two reads) or moved back, 0 when they
    // advanced with no DPC or interrupt time. A backward tolerance here would change nothing: 0
    // elapsed is unknown too. An interrupt delta above the elapsed delta (a processor's counters
    // read up to a tick behind) is unknown, so the share never exceeds 100.
    const auto elapsed = Delta(ElapsedTime(*before.processors), ElapsedTime(*now.processors));
    // Two processor sets of different sizes (a processor added, or reads from threads in groups
    // of different sizes) give sums of different processors: unknown.
    if (now.cpu && interrupt && elapsed && *elapsed > 0 && *interrupt <= *elapsed &&
        before.processors->size() == now.processors->size()) {
      now.cpu->interrupt_percent =
          kPercent * static_cast<double>(*interrupt) / static_cast<double>(*elapsed);
    }
  }
  const double seconds = std::chrono::duration<double>(now.taken - before.taken).count();
  if (now.io && before.io && seconds > 0) {
    const auto read = Delta(before.io->read_bytes, now.io->read_bytes);
    const auto write = Delta(before.io->write_bytes, now.io->write_bytes);
    const auto other = Delta(before.io->other_bytes, now.io->other_bytes);
    if (read && write && other) {
      const auto rate = [seconds](std::uint64_t bytes) {
        return static_cast<std::uint64_t>(static_cast<double>(bytes) / seconds);
      };
      now.io_rates = IoRates{.read_bytes_per_second = rate(*read),
                             .write_bytes_per_second = rate(*write),
                             .other_bytes_per_second = rate(*other)};
    }
  }
  if (now.disks && before.disks) {
    now.disk_active_percent = DiskActivePercent(*before.disks, *now.disks);
  }
  if (now.adapters && before.adapters && seconds > 0) {
    now.network_bytes_per_second = NetworkBytesPerSecond(*before.adapters, *now.adapters, seconds);
  }
}

}  // namespace

std::optional<CpuUsage> SystemCpuUsage(const native::SystemTimes& before,
                                       const native::SystemTimes& now, std::uint32_t processors) {
  const auto idle = TimeDelta(before.idle, now.idle, processors);
  const auto kernel = TimeDelta(before.kernel, now.kernel, processors);
  const auto user = TimeDelta(before.user, now.user, processors);
  if (!idle || !kernel || !user) {
    return std::nullopt;
  }
  return Usage(*idle, *kernel, *user, std::nullopt);
}

std::optional<double> DiskActivePercent(const std::vector<native::DiskReading>& before,
                                        const std::vector<native::DiskReading>& now) {
  double sum = 0;
  std::size_t disks = 0;
  // Every pair: the lists hold a few disks.
  for (const auto& [earlier, disk] : std::views::cartesian_product(before, now)) {
    if (disk.id != earlier.id || disk.query_time <= earlier.query_time ||
        disk.idle_time < earlier.idle_time) {
      continue;
    }
    const auto query = static_cast<double>(disk.query_time - earlier.query_time);
    const auto idle = static_cast<double>(disk.idle_time - earlier.idle_time);
    sum += std::clamp(kPercent * (1 - (idle / query)), 0.0, kPercent);
    ++disks;
  }
  if (disks == 0) {
    return std::nullopt;
  }
  return sum / static_cast<double>(disks);
}

std::uint64_t NetworkBytesPerSecond(const std::vector<native::AdapterReading>& before,
                                    const std::vector<native::AdapterReading>& now,
                                    double seconds) {
  std::uint64_t octets = 0;
  // Every pair: a table holds about a hundred rows.
  for (const auto& [earlier, adapter] : std::views::cartesian_product(before, now)) {
    if (adapter.luid != earlier.luid || !adapter.up || !adapter.connected || !adapter.hardware ||
        adapter.filter || adapter.in_octets < earlier.in_octets ||
        adapter.out_octets < earlier.out_octets) {
      continue;
    }
    octets += (adapter.in_octets - earlier.in_octets) + (adapter.out_octets - earlier.out_octets);
  }
  return static_cast<std::uint64_t>(static_cast<double>(octets) / seconds);
}

SystemSnapshotter::SystemSnapshotter(std::unique_ptr<ProcessorSource> processors,
                                     std::unique_ptr<SystemIoSource> io,
                                     std::unique_ptr<DiskSource> disks,
                                     std::unique_ptr<AdapterSource> adapters)
    : processors_(std::move(processors)),
      io_(std::move(io)),
      disks_(std::move(disks)),
      adapters_(std::move(adapters)) {}

std::shared_ptr<const SystemSnapshot> SystemSnapshotter::Take(const std::stop_token& /*stop*/) {
  auto snapshot = std::make_shared<SystemSnapshot>();
  snapshot->times = native::QuerySystemTimes();
  snapshot->processors = processors_->Counters();
  snapshot->memory = native::QueryPerformanceCounters();
  snapshot->io = io_->Io();
  snapshot->disks = disks_->Disks();
  snapshot->adapters = adapters_->Adapters();
  snapshot->taken = std::chrono::steady_clock::now();
  snapshot->logical_processors = native::LogicalProcessorCount();
  if (previous_) {
    FillDeltas(*snapshot, *previous_);
  }
  previous_ = snapshot;
  return snapshot;
}

}  // namespace qi::snapshot
