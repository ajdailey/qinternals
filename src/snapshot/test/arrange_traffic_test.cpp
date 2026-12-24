// The Network, Disk and Memory % columns: their sort, the rows with a blank rate as one group, and
// their shade. The pseudo rows count as uncounted.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "qi/common/process_key.h"
#include "qi/snapshot/arrange.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/heatmap.h"
#include "qi/snapshot/process_activity.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {
namespace {

constexpr ProcessKey kSmall{.pid = 800, .create_time = 1};
constexpr ProcessKey kLarge{.pid = 100, .create_time = 2};
constexpr ProcessKey kUncounted{.pid = 700, .create_time = 3};
constexpr ProcessKey kIdle{.pid = 0, .create_time = 0};
constexpr std::uint64_t kSmallRate = 3;
constexpr std::uint64_t kLargeRate = 7;

// A flat request by `column` over a process per key in `working_sets`, by its private working set;
// PID 0 is the Idle row.
[[nodiscard]] ArrangeRequest Request(
    ProcessColumn column, const std::vector<std::pair<ProcessKey, std::uint64_t>>& working_sets) {
  auto processes = std::make_shared<ProcessSnapshot>();
  for (const auto& [key, bytes] : working_sets) {
    ProcessRow row;
    row.key = key;
    row.kind = key.pid == kIdle.pid ? RowKind::kIdle : RowKind::kProcess;
    row.name = L"mock.exe";
    row.private_working_set = bytes;
    processes->rows.push_back(row);
  }
  std::ranges::sort(processes->rows, {}, &ProcessRow::key);
  ArrangeRequest request;
  request.processes = processes;
  request.order = {.layout = ProcessLayout::kFlat, .column = column};
  return request;
}

using Rates = std::vector<std::pair<std::uint32_t, std::uint64_t>>;

// The traffic of `rates`, PID and send plus receive rate, half each way.
[[nodiscard]] std::shared_ptr<const ProcessTraffic> TrafficOf(const Rates& rates,
                                                              bool rates_known = true) {
  auto traffic = std::make_shared<ProcessTraffic>();
  traffic->rates_known = rates_known;
  for (const auto& [pid, rate] : rates) {
    traffic->by_pid[pid] = {.send_rate = rate / 2, .receive_rate = rate - (rate / 2)};
  }
  return traffic;
}

// The disk transfers of `rates`, PID and read plus write rate, half each way.
[[nodiscard]] std::shared_ptr<const ProcessDisk> DiskOf(const Rates& rates,
                                                        bool rates_known = true) {
  auto disk = std::make_shared<ProcessDisk>();
  disk->rates_known = rates_known;
  for (const auto& [pid, rate] : rates) {
    disk->by_pid[pid] = {.read_rate = rate / 2, .write_rate = rate - (rate / 2)};
  }
  return disk;
}

[[nodiscard]] std::vector<std::uint32_t> Pids(const ArrangeRequest& request) {
  const ArrangedRows arranged = Arrange(request);
  std::vector<std::uint32_t> pids;
  pids.reserve(arranged.rows.size());
  for (const ArrangedRow& row : arranged.rows) {
    pids.push_back(arranged.Process(row).key.pid);
  }
  return pids;
}

// Network sorts by send plus receive rate, a process without counts as 0, and in key order without
// a table; Memory % sorts as the private working set.
TEST(ProcessArrangementTest, NetworkAndMemoryPercentSortBothWays) {
  const std::vector<std::pair<ProcessKey, std::uint64_t>> rows{
      {kSmall, 1}, {kLarge, 3}, {kUncounted, 2}};
  ArrangeRequest request = Request(ProcessColumn::kNetwork, rows);
  request.traffic = TrafficOf({{kSmall.pid, kSmallRate}, {kLarge.pid, kLargeRate}});
  EXPECT_EQ(Pids(request), (std::vector{kUncounted.pid, kSmall.pid, kLarge.pid}));
  request.order.direction = SortDirection::kDescending;
  EXPECT_EQ(Pids(request), (std::vector{kLarge.pid, kSmall.pid, kUncounted.pid}));
  request.traffic = nullptr;
  EXPECT_EQ(Pids(request), (std::vector{kLarge.pid, kUncounted.pid, kSmall.pid}))
      << "no table: key order";
  request = Request(ProcessColumn::kMemoryPercent, rows);
  EXPECT_EQ(Pids(request), (std::vector{kSmall.pid, kUncounted.pid, kLarge.pid}));
  request.order.direction = SortDirection::kDescending;
  EXPECT_EQ(Pids(request), (std::vector{kLarge.pid, kUncounted.pid, kSmall.pid}));
}

// Rows whose cell is blank are one group in key order, before the active rows ascending and after
// them descending: a rate of 0, a PID used again whose rate is the earlier process's, no counts,
// Idle and Interrupts. Before the rates are known, the rows without counts are last both ways.
TEST(ProcessArrangementTest, BlankRatesSortAsOneGroup) {
  constexpr std::uint32_t kFirstZero = 200;
  constexpr std::uint32_t kReused = 300;
  constexpr std::uint32_t kLastZero = 900;
  const std::vector<std::pair<ProcessKey, std::uint64_t>> rows{
      {kIdle, 0},
      {kLarge, 0},
      {{.pid = kFirstZero, .create_time = 1}, 0},
      {{.pid = kReused, .create_time = 9}, 0},
      {kUncounted, 0},
      {kSmall, 0},
      {{.pid = kLastZero, .create_time = 1}, 0},
      {{.pid = kInterruptsPid, .create_time = 0}, 0}};
  const Rates rates{{kLarge.pid, kLargeRate},
                    {kFirstZero, 0},
                    {kReused, kLargeRate},
                    {kSmall.pid, kSmallRate},
                    {kLastZero, 0}};
  auto traffic = std::make_shared<ProcessTraffic>(*TrafficOf(rates));
  traffic->by_pid.at(kReused).rated_from = 1;
  auto disk = std::make_shared<ProcessDisk>(*DiskOf(rates));
  disk->by_pid.at(kReused).rated_from = 1;
  const Rates zeros{{kFirstZero, 0}, {kLastZero, 0}};
  const std::vector<std::uint32_t> blank{kIdle.pid,      kFirstZero, kReused,
                                         kUncounted.pid, kLastZero,  kInterruptsPid};
  for (const ProcessColumn column : {ProcessColumn::kNetwork, ProcessColumn::kDisk}) {
    SCOPED_TRACE(static_cast<int>(column));
    ArrangeRequest request = Request(column, rows);
    auto processes = std::make_shared<ProcessSnapshot>(*request.processes);
    processes->rows.back().kind = RowKind::kInterrupts;
    request.processes = processes;
    request.traffic = traffic;
    request.disk = disk;
    std::vector<std::uint32_t> ascending = blank;
    ascending.insert(ascending.end(), {kSmall.pid, kLarge.pid});
    EXPECT_EQ(Pids(request), ascending);
    request.order.direction = SortDirection::kDescending;
    std::vector<std::uint32_t> descending{kLarge.pid, kSmall.pid};
    descending.insert(descending.end(), blank.begin(), blank.end());
    EXPECT_EQ(Pids(request), descending);
    request.traffic = TrafficOf(zeros, false);
    request.disk = DiskOf(zeros, false);
    const std::vector<std::uint32_t> unrated{kFirstZero, kLastZero,     kIdle.pid,
                                             kLarge.pid, kReused,       kUncounted.pid,
                                             kSmall.pid, kInterruptsPid};
    EXPECT_EQ(Pids(request), unrated) << "no rates yet";
    request.order.direction = SortDirection::kAscending;
    EXPECT_EQ(Pids(request), unrated) << "no rates yet";
  }
}

// Memory % takes the memory scale; Network the largest rate shown, an uncounted row unshaded.
TEST(HeatmapTest, MemoryPercentAndNetworkFollowTheirScales) {
  constexpr std::uint64_t kMemory = 1000;
  constexpr std::uint64_t kMost = 40;
  ArrangeRequest request =
      Request(ProcessColumn::kPid, {{kSmall, kMemory / 4}, {kLarge, 0}, {kUncounted, 0}});
  request.heatmap = true;
  request.physical_bytes = kMemory;
  request.traffic = TrafficOf({{kSmall.pid, kMost / 4}, {kLarge.pid, kMost}});
  const auto heat = [&request](std::uint32_t pid) {
    const ArrangedRows arranged = Arrange(request);
    for (const ArrangedRow& row : arranged.rows) {
      if (arranged.Process(row).key.pid == pid) {
        return row.heat;
      }
    }
    return HeatFractions{};
  };
  EXPECT_EQ(heat(kSmall.pid).memory_percent, 0.25F);
  EXPECT_EQ(heat(kSmall.pid).network, 0.25F);
  EXPECT_EQ(heat(kLarge.pid).network, 1.0F) << "the largest shown";
  EXPECT_EQ(heat(kUncounted.pid), HeatFractions{}) << "uncounted";
  request.traffic = nullptr;
  EXPECT_EQ(heat(kLarge.pid).network, 0.0F) << "no table";
}

// Traffic credited to PID 0 neither sorts, shades nor scales the Idle row, whose cell is blank.
TEST(ProcessArrangementTest, TheIdleRowIsUncounted) {
  constexpr std::uint64_t kMost = 40;
  ArrangeRequest request = Request(ProcessColumn::kNetwork, {{kIdle, 0}, {kSmall, 0}, {kLarge, 0}});
  request.traffic =
      TrafficOf({{kIdle.pid, kMost * 2}, {kSmall.pid, kMost / 4}, {kLarge.pid, kMost}});
  EXPECT_EQ(Pids(request), (std::vector{kIdle.pid, kSmall.pid, kLarge.pid}));
  request.order.direction = SortDirection::kDescending;
  EXPECT_EQ(Pids(request), (std::vector{kLarge.pid, kSmall.pid, kIdle.pid}));
  request.heatmap = true;
  const ArrangedRows arranged = Arrange(request);
  for (const ArrangedRow& row : arranged.rows) {
    const std::uint32_t pid = arranged.Process(row).key.pid;
    EXPECT_EQ(row.heat.network, pid == kIdle.pid ? 0.0F : pid == kLarge.pid ? 1.0F : 0.25F) << pid;
  }
}

// Disk sorts, shades and leaves the Idle row out as Network does, by read plus write rate.
TEST(ProcessArrangementTest, DiskSortsAndShadesByReadPlusWriteRate) {
  constexpr std::uint64_t kMost = 40;
  ArrangeRequest request = Request(ProcessColumn::kDisk, {{kIdle, 0}, {kSmall, 0}, {kLarge, 0}});
  request.traffic = TrafficOf({{kSmall.pid, kMost}});  // Another column's.
  auto disk = std::make_shared<ProcessDisk>();
  disk->by_pid[kIdle.pid] = {.read_rate = 2 * kMost};
  disk->by_pid[kSmall.pid] = {.read_rate = kMost / 4};
  disk->by_pid[kLarge.pid] = {.read_rate = kMost / 2, .write_rate = kMost / 2};
  request.disk = disk;
  request.order.direction = SortDirection::kDescending;
  EXPECT_EQ(Pids(request), (std::vector{kLarge.pid, kSmall.pid, kIdle.pid}));
  request.heatmap = true;
  const ArrangedRows arranged = Arrange(request);
  EXPECT_EQ(arranged.disk, request.disk);
  ASSERT_EQ(arranged.rows.size(), 3U);
  EXPECT_EQ(arranged.rows.at(0).heat.disk, 1.0F);
  EXPECT_EQ(arranged.rows.at(1).heat.disk, 0.25F);
  EXPECT_EQ(arranged.rows.at(2).heat.disk, 0.0F);
}

}  // namespace
}  // namespace qi::snapshot
