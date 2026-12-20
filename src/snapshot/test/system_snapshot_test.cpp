// System snapshots of this system: first deltas unknown, then CPU, memory and I/O in range.

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/native/processes.h"
#include "qi/snapshot/sources.h"
#include "qi/snapshot/system_snapshotter.h"

namespace qi::snapshot {
namespace {

constexpr double kAllProcessors = 100.0;
constexpr std::chrono::milliseconds kTickBound{2000};
constexpr std::uint64_t kSecond = 10'000'000;
constexpr std::uint64_t kTick = 156'250;

// `Take` reads a time up to one tick per processor behind an earlier read as no change, for kernel
// and for user. A read past `before` by more than two ticks per processor guarantees
// that a later read inside that tolerance has kernel plus user past `before` too.
[[nodiscard]] std::uint64_t Margin(std::uint64_t processors) { return 2 * kTick * processors; }

// GetSystemTimes and the per-processor times advance on the clock tick (15.6 ms by default): two
// snapshots taken back to back usually read equal totals, and deltas stay unknown. Polls, at
// most kTickBound, until kernel plus user pass `before` by more than Margin(processors).
[[nodiscard]] bool WaitForSystemTimesToPass(const native::SystemTimes& before,
                                            std::uint32_t processors) {
  const auto deadline = std::chrono::steady_clock::now() + kTickBound;
  while (std::chrono::steady_clock::now() < deadline) {
    const Result<native::SystemTimes> now = native::QuerySystemTimes();
    if (now && now->kernel + now->user > before.kernel + before.user + Margin(processors)) {
      return true;
    }
    std::this_thread::yield();
  }
  return false;
}

[[nodiscard]] std::uint64_t Elapsed(const std::vector<native::ProcessorCounters>& counters) {
  std::uint64_t sum = 0;
  for (const native::ProcessorCounters& processor : counters) {
    sum += processor.kernel + processor.user;
  }
  return sum;
}

[[nodiscard]] std::uint64_t DpcAndInterrupt(
    const std::vector<native::ProcessorCounters>& counters) {
  std::uint64_t sum = 0;
  for (const native::ProcessorCounters& processor : counters) {
    sum += processor.dpc + processor.interrupt;
  }
  return sum;
}

// The interrupt percent needs the processor counters to advance too, and a tick can fall between
// a snapshot's GetSystemTimes and its processor read: GetSystemTimes passing is not enough. Polls,
// at most kTickBound, until both pass the first snapshot's by more than Margin: logical_processors
// for GetSystemTimes, the processor count for the processor counters.
[[nodiscard]] bool WaitForBothClocksToPass(const SystemSnapshot& first) {
  if (!first.times || !first.processors) {
    return false;
  }
  const std::uint64_t times_before =
      first.times->kernel + first.times->user + Margin(first.logical_processors);
  const std::uint64_t processors_before =
      Elapsed(*first.processors) + Margin(first.processors->size());
  const auto deadline = std::chrono::steady_clock::now() + kTickBound;
  while (std::chrono::steady_clock::now() < deadline) {
    const Result<native::SystemTimes> times = native::QuerySystemTimes();
    const Result<std::vector<native::ProcessorCounters>> processors =
        native::QueryProcessorCounters();
    if (times && processors && times->kernel + times->user > times_before &&
        Elapsed(*processors) > processors_before) {
      return true;
    }
    std::this_thread::yield();
  }
  return false;
}

// cpu known in `now`; a failure prints both GetSystemTimes readings, or names the one missing.
[[nodiscard]] ::testing::AssertionResult CpuKnown(const SystemSnapshot& before,
                                                  const SystemSnapshot& now) {
  if (!before.times || !now.times) {
    return ::testing::AssertionFailure()
           << "GetSystemTimes failed: before " << before.times.has_value() << ", Take "
           << now.times.has_value();
  }
  if (now.cpu) {
    return ::testing::AssertionSuccess();
  }
  const auto print = [](const native::SystemTimes& times) {
    return "idle " + std::to_string(times.idle) + ", kernel " + std::to_string(times.kernel) +
           ", user " + std::to_string(times.user);
  };
  return ::testing::AssertionFailure()
         << "cpu unknown; before: " << print(*before.times) << "; Take: " << print(*now.times)
         << "; logical processors " << now.logical_processors;
}

[[nodiscard]] bool InRange(const CpuUsage& usage) {
  return usage.total_percent >= 0 && usage.total_percent <= kAllProcessors &&
         usage.kernel_percent >= 0 && usage.kernel_percent <= usage.total_percent;
}

constexpr double kHalf = 50.0;

// GetSystemTimes sums per-processor times read at different moments: idle can advance past kernel
// over a short interval, and is clamped to it.
TEST(SystemSnapshotTest, IdleAboveKernelCountsAsAllKernelTimeIdle) {
  const native::SystemTimes before{.idle = kSecond, .kernel = 2 * kSecond, .user = kSecond};
  const native::SystemTimes now{.idle = before.idle + kSecond + kTick,
                                .kernel = before.kernel + kSecond,
                                .user = 2 * kSecond};
  const std::optional<CpuUsage> usage = SystemCpuUsage(before, now, 1);
  ASSERT_TRUE(usage);
  EXPECT_DOUBLE_EQ(usage.value_or(CpuUsage{}).total_percent, kHalf);
  EXPECT_DOUBLE_EQ(usage.value_or(CpuUsage{}).kernel_percent, 0.0);
}

// A time back by at most one tick per processor reads as no change; a larger move is unknown.
TEST(SystemSnapshotTest, ABackwardMoveBeyondATickPerProcessorIsUnknown) {
  const native::SystemTimes before{.idle = kSecond, .kernel = 2 * kSecond, .user = kSecond};
  native::SystemTimes now{
      .idle = before.idle, .kernel = before.kernel - 2 * kTick, .user = 2 * kSecond};
  const std::optional<CpuUsage> two_ticks_on_two = SystemCpuUsage(before, now, 2);
  ASSERT_TRUE(two_ticks_on_two);
  EXPECT_DOUBLE_EQ(two_ticks_on_two.value_or(CpuUsage{}).total_percent, kAllProcessors);
  EXPECT_DOUBLE_EQ(two_ticks_on_two.value_or(CpuUsage{}).kernel_percent, 0.0);
  EXPECT_FALSE(SystemCpuUsage(before, now, 1));
  now.kernel = before.kernel;
  now.user = before.user - kTick;
  EXPECT_FALSE(SystemCpuUsage(before, now, 1)) << "nothing advanced";
  now.kernel = before.kernel + 1;
  EXPECT_TRUE(SystemCpuUsage(before, now, 1)) << "user a tick back, kernel advanced";
}

TEST(SystemSnapshotTest, DeltasAreUnknownFirstThenInRange) {
  SystemSnapshotter snapshotter(std::make_unique<NtProcessorSource>(),
                                std::make_unique<NtSystemIoSource>(),
                                std::make_unique<UnavailableDiskSource>(L"mock reason"),
                                std::make_unique<UnavailableAdapterSource>(L"mock reason"));
  const std::shared_ptr<const SystemSnapshot> first = snapshotter.Take(std::stop_token());
  ASSERT_TRUE(first->times && first->processors && first->memory && first->io) << "a query failed";
  EXPECT_FALSE(first->cpu);
  EXPECT_FALSE(first->processor_usage);
  EXPECT_FALSE(first->io_rates);
  EXPECT_EQ(first->logical_processors, native::LogicalProcessorCount());
  EXPECT_GT(first->memory->physical_total, 0U);

  ASSERT_TRUE(WaitForBothClocksToPass(*first));
  const std::shared_ptr<const SystemSnapshot> second = snapshotter.Take(std::stop_token());
  ASSERT_TRUE(CpuKnown(*first, *second));
  ASSERT_TRUE(second->processor_usage && second->io_rates);
  ASSERT_TRUE(second->processors);
  const CpuUsage cpu = second->cpu.value_or(CpuUsage{});
  EXPECT_TRUE(InRange(cpu));
  EXPECT_GE(cpu.interrupt_percent.value_or(-1), 0.0)
      << "elapsed " << Elapsed(*first->processors) << " -> " << Elapsed(*second->processors)
      << ", DPC and interrupt " << DpcAndInterrupt(*first->processors) << " -> "
      << DpcAndInterrupt(*second->processors);
  const std::vector<std::optional<CpuUsage>> processors =
      second->processor_usage.value_or(std::vector<std::optional<CpuUsage>>{});
  EXPECT_EQ(processors.size(), second->processors->size());
  // A processor whose times did not advance in the interval has no entry.
  for (const std::optional<CpuUsage>& processor : processors) {
    if (processor) {
      EXPECT_TRUE(InRange(processor.value_or(CpuUsage{})));
    }
  }
}

TEST(SystemSnapshotTest, UnavailableSourcesLeaveTheirFieldsEmpty) {
  SystemSnapshotter snapshotter(std::make_unique<UnavailableProcessorSource>(L"mock reason"),
                                std::make_unique<UnavailableSystemIoSource>(L"mock reason"),
                                std::make_unique<UnavailableDiskSource>(L"mock reason"),
                                std::make_unique<UnavailableAdapterSource>(L"mock reason"));
  const std::shared_ptr<const SystemSnapshot> first = snapshotter.Take(std::stop_token());
  ASSERT_TRUE(first->times) << first->times.error().ToString();
  ASSERT_TRUE(WaitForSystemTimesToPass(*first->times, first->logical_processors));
  const std::shared_ptr<const SystemSnapshot> second = snapshotter.Take(std::stop_token());
  ASSERT_FALSE(second->processors);
  EXPECT_EQ(second->processors.error().code(), kErrorNotSupported);
  EXPECT_FALSE(second->io);
  EXPECT_FALSE(second->processor_usage);
  EXPECT_FALSE(second->io_rates);
  ASSERT_TRUE(CpuKnown(*first, *second));
  EXPECT_FALSE(second->cpu.value_or(CpuUsage{}).interrupt_percent);
}

// Processor counters a test sets between snapshots.
class FakeProcessors final : public ProcessorSource {
 public:
  explicit FakeProcessors(std::shared_ptr<std::vector<native::ProcessorCounters>> counters)
      : counters_(std::move(counters)) {}
  [[nodiscard]] Result<std::vector<native::ProcessorCounters>> Counters() override {
    return *counters_;
  }

 private:
  std::shared_ptr<std::vector<native::ProcessorCounters>> counters_;
};

[[nodiscard]] std::shared_ptr<const SystemSnapshot> TakeAfterTheMargin(
    SystemSnapshotter& snapshotter, const SystemSnapshot& previous) {
  EXPECT_TRUE(previous.times &&
              WaitForSystemTimesToPass(*previous.times, previous.logical_processors));
  return snapshotter.Take(std::stop_token());
}

// The interrupt percent of the interval the processor counters measure: unknown when they did not
// advance, 0 when they advanced with no DPC or interrupt time, the share otherwise.
TEST(SystemSnapshotTest, TheInterruptPercentFollowsTheProcessorCounters) {
  constexpr std::uint64_t kQuarter = kSecond / 4;
  constexpr double kQuarterPercent = 25.0;
  auto counters = std::make_shared<std::vector<native::ProcessorCounters>>(
      1, native::ProcessorCounters{.idle = 0,
                                   .kernel = kSecond,
                                   .user = 0,
                                   .dpc = 0,
                                   .interrupt = 0,
                                   .interrupt_count = 0,
                                   .dpc_count = 0});
  SystemSnapshotter snapshotter(std::make_unique<FakeProcessors>(counters),
                                std::make_unique<UnavailableSystemIoSource>(L"mock reason"),
                                std::make_unique<UnavailableDiskSource>(L"mock reason"),
                                std::make_unique<UnavailableAdapterSource>(L"mock reason"));
  const std::shared_ptr<const SystemSnapshot> first = snapshotter.Take(std::stop_token());

  // Counters unchanged: the interval they measure is empty.
  const std::shared_ptr<const SystemSnapshot> unchanged = TakeAfterTheMargin(snapshotter, *first);
  ASSERT_TRUE(CpuKnown(*first, *unchanged));
  EXPECT_FALSE(unchanged->cpu.value_or(CpuUsage{}).interrupt_percent);

  // A second of processor time with no DPC or interrupt time.
  counters->front().kernel += kSecond;
  const std::shared_ptr<const SystemSnapshot> quiet = TakeAfterTheMargin(snapshotter, *unchanged);
  ASSERT_TRUE(CpuKnown(*unchanged, *quiet));
  EXPECT_EQ(quiet->cpu.value_or(CpuUsage{}).interrupt_percent, std::optional<double>(0.0));

  // A second with a quarter of it in DPCs.
  counters->front().kernel += kSecond;
  counters->front().dpc += kQuarter;
  const std::shared_ptr<const SystemSnapshot> busy = TakeAfterTheMargin(snapshotter, *quiet);
  ASSERT_TRUE(CpuKnown(*quiet, *busy));
  EXPECT_DOUBLE_EQ(busy->cpu.value_or(CpuUsage{}).interrupt_percent.value_or(-1), kQuarterPercent);

  // A processor more: the sums cover different processors.
  counters->push_back(counters->front());
  const std::shared_ptr<const SystemSnapshot> grown = TakeAfterTheMargin(snapshotter, *busy);
  ASSERT_TRUE(CpuKnown(*busy, *grown));
  EXPECT_FALSE(grown->cpu.value_or(CpuUsage{}).interrupt_percent);
}

// The DPC and interrupt sum over two processors back by at most two ticks reads as no change; three
// ticks back is unknown, and so is a sum that advanced more than the elapsed time.
TEST(SystemSnapshotTest, TheInterruptSumToleratesOneTickPerProcessorBack) {
  const native::ProcessorCounters start{.idle = 0,
                                        .kernel = kSecond,
                                        .user = 0,
                                        .dpc = 2 * kTick + 3 * kTick,  // Room for both steps back.
                                        .interrupt = 0,
                                        .interrupt_count = 0,
                                        .dpc_count = 0};
  auto counters = std::make_shared<std::vector<native::ProcessorCounters>>(2, start);
  SystemSnapshotter snapshotter(std::make_unique<FakeProcessors>(counters),
                                std::make_unique<UnavailableSystemIoSource>(L"mock reason"),
                                std::make_unique<UnavailableDiskSource>(L"mock reason"),
                                std::make_unique<UnavailableAdapterSource>(L"mock reason"));
  const std::shared_ptr<const SystemSnapshot> first = snapshotter.Take(std::stop_token());

  counters->at(0).dpc -= 2 * kTick;
  counters->at(0).kernel -= 2 * kTick;
  counters->at(1).kernel += kSecond;
  const std::shared_ptr<const SystemSnapshot> two_back = TakeAfterTheMargin(snapshotter, *first);
  ASSERT_TRUE(CpuKnown(*first, *two_back));
  EXPECT_EQ(two_back->cpu.value_or(CpuUsage{}).interrupt_percent, std::optional<double>(0.0));

  counters->at(0).dpc -= 3 * kTick;
  counters->at(0).kernel -= 3 * kTick;
  counters->at(1).kernel += kSecond;
  const std::shared_ptr<const SystemSnapshot> three_back =
      TakeAfterTheMargin(snapshotter, *two_back);
  ASSERT_TRUE(CpuKnown(*two_back, *three_back));
  EXPECT_FALSE(three_back->cpu.value_or(CpuUsage{}).interrupt_percent);

  // One processor's kernel a tick back, the other's a tick and 100 ns on with a tick of DPC time:
  // the interrupt delta (one tick) exceeds the elapsed delta (100 ns), unknown rather than above
  // 100.
  counters->at(0).kernel -= kTick;
  counters->at(1).kernel += kTick + 1;
  counters->at(1).dpc += kTick;
  const std::shared_ptr<const SystemSnapshot> above_elapsed =
      TakeAfterTheMargin(snapshotter, *three_back);
  ASSERT_TRUE(CpuKnown(*three_back, *above_elapsed));
  EXPECT_FALSE(above_elapsed->cpu.value_or(CpuUsage{}).interrupt_percent);
}

// Per processor, the same rules with a tolerance of one tick: idle above kernel clamped, one tick
// back read as no change, more than that unknown; interrupt_percent unknown when the DPC delta
// exceeds the kernel delta.
TEST(SystemSnapshotTest, ProcessorUsageClampsIdleAndToleratesOneTickBack) {
  const native::ProcessorCounters start{.idle = kSecond,
                                        .kernel = 2 * kSecond,
                                        .user = kSecond,
                                        .dpc = 0,
                                        .interrupt = 0,
                                        .interrupt_count = 0,
                                        .dpc_count = 0};
  constexpr std::size_t kProcessors = 5;
  auto counters = std::make_shared<std::vector<native::ProcessorCounters>>(kProcessors, start);
  SystemSnapshotter snapshotter(std::make_unique<FakeProcessors>(counters),
                                std::make_unique<UnavailableSystemIoSource>(L"mock reason"),
                                std::make_unique<UnavailableDiskSource>(L"mock reason"),
                                std::make_unique<UnavailableAdapterSource>(L"mock reason"));
  const std::shared_ptr<const SystemSnapshot> first = snapshotter.Take(std::stop_token());
  counters->at(0).idle += kSecond + kTick;
  counters->at(0).kernel += kSecond;
  counters->at(0).user += kSecond;
  counters->at(1).kernel -= kTick;
  counters->at(1).user += kSecond;
  counters->at(2).kernel -= kTick + 1;
  counters->at(2).user += kSecond;
  counters->at(3).kernel += kTick;
  counters->at(3).user += kTick;
  counters->at(3).dpc += kTick;
  counters->at(4).kernel -= kTick;
  counters->at(4).user += 1;
  counters->at(4).dpc += kTick;
  const std::shared_ptr<const SystemSnapshot> second = snapshotter.Take(std::stop_token());
  ASSERT_TRUE(second->processor_usage);
  const std::vector<std::optional<CpuUsage>> usage =
      second->processor_usage.value_or(std::vector<std::optional<CpuUsage>>{});
  ASSERT_EQ(usage.size(), kProcessors);
  ASSERT_TRUE(usage.at(0) && usage.at(1) && usage.at(3) && usage.at(4));
  EXPECT_DOUBLE_EQ(usage.at(0).value_or(CpuUsage{}).total_percent, kHalf);
  EXPECT_DOUBLE_EQ(usage.at(0).value_or(CpuUsage{}).kernel_percent, 0.0);
  EXPECT_DOUBLE_EQ(usage.at(1).value_or(CpuUsage{}).total_percent, kAllProcessors);
  EXPECT_FALSE(usage.at(2));
  EXPECT_DOUBLE_EQ(usage.at(3).value_or(CpuUsage{}).interrupt_percent.value_or(-1), kHalf);
  EXPECT_FALSE(usage.at(4).value_or(CpuUsage{}).interrupt_percent);
}

}  // namespace
}  // namespace qi::snapshot
