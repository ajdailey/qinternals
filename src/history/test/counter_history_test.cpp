// CounterHistory over snapshots built in memory: ring wrap, eviction by absence and by the cap,
// slice immutability.

#include "qi/history/counter_history.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/system_snapshot.h"

namespace qi::history {
namespace {

using snapshot::ProcessRow;
using snapshot::ProcessSnapshot;
using snapshot::SystemSnapshot;

constexpr std::size_t kCapacity = 4;
constexpr std::uint64_t kMib = std::uint64_t{1} << 20U;
constexpr std::uint32_t kKibPerMib = 1024;
constexpr std::size_t kRoomy = 8;  // A process cap no test reaches.
// Mock PIDs.
constexpr std::uint32_t kA = 8;
constexpr std::uint32_t kB = 12;
constexpr std::uint32_t kC = 16;
constexpr std::uint32_t kD = 20;

[[nodiscard]] ProcessKey Key(std::uint32_t pid) {
  return ProcessKey{.pid = pid, .create_time = pid};
}

// One row per PID, each with `private_mib` MiB private bytes and cpu_percent = PID.
[[nodiscard]] ProcessSnapshot Processes(const std::vector<std::uint32_t>& pids,
                                        std::uint64_t private_mib) {
  ProcessSnapshot snapshot;
  for (const std::uint32_t pid : pids) {
    ProcessRow row;
    row.key = Key(pid);
    row.private_bytes = private_mib * kMib;
    row.working_set = private_mib * kMib;
    row.cpu_percent = static_cast<double>(pid);
    row.io_bytes_per_second = 0;
    snapshot.rows.push_back(row);
  }
  return snapshot;
}

[[nodiscard]] SystemSnapshot System(double cpu) {
  SystemSnapshot system;
  system.cpu = snapshot::CpuUsage{
      .total_percent = cpu, .kernel_percent = 0, .interrupt_percent = std::nullopt};
  return system;
}

TEST(CounterHistoryTest, ARingKeepsTheNewestSamplesOldestFirst) {
  CounterHistory history({.capacity = kCapacity, .max_processes = 2});
  constexpr std::uint64_t kAppends = 6;
  for (std::uint64_t i = 1; i <= kAppends; ++i) {
    history.Append(Processes({kA}, i), System(static_cast<double>(i)));
  }
  constexpr std::uint64_t kOldest = kAppends - kCapacity + 1;
  const std::shared_ptr<const SystemSlice> system = history.System();
  EXPECT_EQ(system->last_tick, kAppends);
  ASSERT_EQ(system->samples.size(), kCapacity);
  EXPECT_DOUBLE_EQ(system->samples.front().cpu.value_or(snapshot::CpuUsage{}).total_percent,
                   static_cast<double>(kOldest));
  EXPECT_DOUBLE_EQ(system->samples.back().cpu.value_or(snapshot::CpuUsage{}).total_percent,
                   static_cast<double>(kAppends));
  const std::shared_ptr<const ProcessSlice> process = history.Process(Key(kA));
  ASSERT_NE(process, nullptr);
  EXPECT_EQ(process->last_tick, kAppends);
  ASSERT_EQ(process->samples.size(), kCapacity);
  EXPECT_EQ(process->samples.front().private_kib, kOldest * kKibPerMib);
  EXPECT_EQ(process->samples.back().private_kib, kAppends * kKibPerMib);
  EXPECT_TRUE(process->samples.back().deltas_known);
  EXPECT_TRUE(process->samples.back().memory_known);
}

// Past kFirstSamples the storage doubles under Append; the samples keep their order through each
// growth and the wrap.
TEST(CounterHistoryTest, ARingGrowsAndKeepsItsOrder) {
  constexpr std::size_t kGrowing = 40;
  constexpr std::uint64_t kAppends = 50;
  CounterHistory history({.capacity = kGrowing, .max_processes = 2});
  for (std::uint64_t i = 1; i <= kAppends; ++i) {
    history.Append(Processes({kA}, i), System(static_cast<double>(i)));
  }
  const std::shared_ptr<const ProcessSlice> process = history.Process(Key(kA));
  ASSERT_NE(process, nullptr);
  ASSERT_EQ(process->samples.size(), kGrowing);
  for (std::size_t i = 0; i < kGrowing; ++i) {
    EXPECT_EQ(process->samples.at(i).private_kib, (kAppends - kGrowing + 1 + i) * kKibPerMib) << i;
  }
  const std::shared_ptr<const SystemSlice> system = history.System();
  ASSERT_EQ(system->samples.size(), kGrowing);
  EXPECT_DOUBLE_EQ(system->samples.back().cpu.value_or(snapshot::CpuUsage{}).total_percent,
                   static_cast<double>(kAppends));
}

TEST(CounterHistoryTest, ARingIsFreedAfterAFullRingOfAbsence) {
  CounterHistory history({.capacity = kCapacity, .max_processes = kRoomy});
  history.Append(Processes({kA, kB}, 1), System(1));
  for (std::size_t i = 1; i < kCapacity; ++i) {
    history.Append(Processes({kA}, 1), System(1));
  }
  ASSERT_NE(history.Process(Key(kB)), nullptr) << "absent for capacity - 1 appends";
  EXPECT_EQ(history.Process(Key(kB))->last_tick, 1U);
  history.Append(Processes({kA}, 1), System(1));
  EXPECT_EQ(history.Process(Key(kB)), nullptr);
  EXPECT_EQ(history.tracked(), 1U);
}

TEST(CounterHistoryTest, TheCapEvictsTheLongestAbsentThenRefuses) {
  CounterHistory history({.capacity = kCapacity, .max_processes = 2});
  history.Append(Processes({kA, kB}, 1), System(1));
  history.Append(Processes({kB}, 1), System(1));  // kA absent since tick 1.
  history.Append(Processes({kB, kC}, 1), System(1));
  EXPECT_EQ(history.Process(Key(kA)), nullptr);
  EXPECT_NE(history.Process(Key(kC)), nullptr);
  EXPECT_EQ(history.untracked(), 0U);
  // Both tracked processes still run: the new one gets no ring.
  history.Append(Processes({kB, kC, kD}, 1), System(1));
  EXPECT_EQ(history.Process(Key(kD)), nullptr);
  EXPECT_EQ(history.untracked(), 1U);
  EXPECT_EQ(history.tracked(), 2U);
}

TEST(CounterHistoryTest, ASliceDoesNotChangeAfterLaterAppends) {
  CounterHistory history({.capacity = kCapacity, .max_processes = 2});
  history.Append(Processes({kA}, 1), System(1));
  history.Append(Processes({kA}, 2), System(2));
  const std::shared_ptr<const SystemSlice> system = history.System();
  const std::shared_ptr<const ProcessSlice> process = history.Process(Key(kA));
  ASSERT_NE(process, nullptr);
  const std::vector<SystemSample> system_before = system->samples;
  const std::vector<ProcessSample> process_before = process->samples;
  for (std::uint64_t i = 3; i < 3 + (2 * kCapacity); ++i) {
    history.Append(Processes({kA}, i), System(static_cast<double>(i)));
  }
  EXPECT_EQ(system->samples, system_before);
  EXPECT_EQ(process->samples, process_before);
  EXPECT_EQ(system->last_tick, 2U);
}

TEST(CounterHistoryTest, FirstSamplesMarkDeltasUnknown) {
  CounterHistory history({.capacity = kCapacity, .max_processes = 2});
  ProcessSnapshot first = Processes({kA}, 1);
  first.rows.front().cpu_percent.reset();
  first.rows.front().io_bytes_per_second.reset();
  SystemSnapshot system;
  history.Append(first, system);
  const std::shared_ptr<const ProcessSlice> process = history.Process(Key(kA));
  ASSERT_NE(process, nullptr);
  ASSERT_EQ(process->samples.size(), 1U);
  EXPECT_FALSE(process->samples.front().deltas_known);
  EXPECT_FALSE(history.System()->samples.front().cpu);
}

// A process list without the memory counters (Toolhelp32 on a process it cannot open).
TEST(CounterHistoryTest, ASampleWithoutMemoryCountersMarksThemUnknown) {
  CounterHistory history({.capacity = kCapacity, .max_processes = 2});
  ProcessSnapshot unopened = Processes({kA}, 1);
  unopened.rows.front().private_bytes.reset();
  unopened.rows.front().working_set.reset();
  history.Append(unopened, SystemSnapshot{});
  const std::shared_ptr<const ProcessSlice> process = history.Process(Key(kA));
  ASSERT_NE(process, nullptr);
  ASSERT_EQ(process->samples.size(), 1U);
  EXPECT_FALSE(process->samples.front().memory_known);
  EXPECT_EQ(process->samples.front().private_kib, 0U);
}

}  // namespace
}  // namespace qi::history
