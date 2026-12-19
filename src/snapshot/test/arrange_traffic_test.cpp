// The Network and Memory % columns: their sort, an uncounted process last, and their shade.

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
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/process_traffic.h"

namespace qi::snapshot {
namespace {

constexpr ProcessKey kSmall{.pid = 800, .create_time = 1};
constexpr ProcessKey kLarge{.pid = 100, .create_time = 2};
constexpr ProcessKey kUncounted{.pid = 700, .create_time = 3};

// A flat request by `column` over a process per key in `working_sets`, by its private working set.
[[nodiscard]] ArrangeRequest Request(
    ProcessColumn column, const std::vector<std::pair<ProcessKey, std::uint64_t>>& working_sets) {
  auto processes = std::make_shared<ProcessSnapshot>();
  for (const auto& [key, bytes] : working_sets) {
    ProcessRow row;
    row.key = key;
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

// The traffic of `rates`, PID and send plus receive rate, half each way.
[[nodiscard]] std::shared_ptr<const ProcessTraffic> TrafficOf(
    const std::vector<std::pair<std::uint32_t, std::uint64_t>>& rates) {
  auto traffic = std::make_shared<ProcessTraffic>();
  for (const auto& [pid, rate] : rates) {
    traffic->by_pid[pid] = {.send_rate = rate / 2, .receive_rate = rate - (rate / 2)};
  }
  return traffic;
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

// Network sorts by send plus receive rate, a process without counts last both ways, and every row
// as uncounted without a table; Memory % sorts as the private working set.
TEST(ProcessArrangementTest, NetworkAndMemoryPercentSortUncountedLast) {
  const std::vector<std::pair<ProcessKey, std::uint64_t>> rows{
      {kSmall, 1}, {kLarge, 3}, {kUncounted, 2}};
  ArrangeRequest request = Request(ProcessColumn::kNetwork, rows);
  request.traffic = TrafficOf({{kSmall.pid, 3}, {kLarge.pid, 7}});
  EXPECT_EQ(Pids(request), (std::vector{kSmall.pid, kLarge.pid, kUncounted.pid}));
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

}  // namespace
}  // namespace qi::snapshot
