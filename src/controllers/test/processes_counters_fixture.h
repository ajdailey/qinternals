// What the tests of ProcessesController's counters sessions share: the updates of each session and
// the fixture that delivers them.

#pragma once

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include "processes_fixture.h"
#include "qi/controllers/processes_controller.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/services/disk_counters_service.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/process_activity.h"

namespace qi::controllers {

inline constexpr services::CounterSubscriber kProcesses = services::CounterSubscriber::kProcessList;

[[nodiscard]] inline services::CounterUpdate Counting(std::uint64_t rate) {
  auto traffic = std::make_shared<snapshot::ProcessTraffic>();
  traffic->by_pid[kMockProcess.pid] = {.send_rate = rate};
  auto table = std::make_shared<services::NetworkCounterTable>();
  table->traffic = std::move(traffic);
  return {.status = services::CounterStatus::kCounting,
          .since = std::chrono::system_clock::now(),
          .table = std::move(table)};
}

[[nodiscard]] inline services::DiskCounterUpdate CountingDisk(std::uint64_t rate) {
  auto disk = std::make_shared<snapshot::ProcessDisk>();
  disk->by_pid[kMockProcess.pid] = {.read_rate = rate};
  return {.status = services::CounterStatus::kCounting,
          .since = std::chrono::system_clock::now(),
          .table = std::move(disk)};
}

// The updates before a session's first rate interval has ended.
[[nodiscard]] inline services::CounterUpdate Unrated() {
  auto traffic = std::make_shared<snapshot::ProcessTraffic>();
  traffic->rates_known = false;
  auto table = std::make_shared<services::NetworkCounterTable>();
  table->rates_known = false;
  table->traffic = std::move(traffic);
  return {.status = services::CounterStatus::kCounting, .since = {}, .table = std::move(table)};
}
[[nodiscard]] inline services::DiskCounterUpdate UnratedDisk() {
  auto disk = std::make_shared<snapshot::ProcessDisk>();
  disk->rates_known = false;
  return {.status = services::CounterStatus::kCounting, .since = {}, .table = std::move(disk)};
}

class ProcessesCountersTest : public ProcessesControllerTest {
 protected:
  void Deliver(const services::CounterUpdate& update) {
    counters().DeliverCounters(update, kProcesses);
    dispatcher().Drain();
  }
  void DeliverDisk(const services::DiskCounterUpdate& update) {
    disk_counters().DeliverCounters(update, kProcesses);
    dispatcher().Drain();
  }
  [[nodiscard]] std::shared_ptr<const snapshot::ProcessDisk> ArrangedDisk() {
    return service().requests().empty() ? nullptr : service().requests().back().disk;
  }
  void CompleteArrangement() {
    ASSERT_TRUE(service().CompleteArrange());
    dispatcher().Drain();
  }
  void DeliverBoth(std::uint64_t rate) {
    Deliver(Counting(rate));
    DeliverDisk(CountingDisk(rate));
  }
  void DeliverBothUnrated() {
    Deliver(Unrated());
    DeliverDisk(UnratedDisk());
  }
  // The rates in kMockProcess's cells, from what the page reads: 0 shows blank.
  void ExpectCells(std::uint64_t network, std::uint64_t disk) {
    const ProcessesState& state = controller().state();
    const snapshot::ArrangedRows& rows = *view().shown().back();
    EXPECT_EQ(state.traffic.status == services::CounterStatus::kCounting && state.traffic_in_rows
                  ? rows.traffic->RateOf(kMockProcess).value_or(0)
                  : 0,
              network);
    EXPECT_EQ(state.disk_counters.status == services::CounterStatus::kCounting && state.disk_in_rows
                  ? rows.disk->RateOf(kMockProcess).value_or(0)
                  : 0,
              disk);
  }
  // Paused with no rates shown, both sessions: a table without rates arranges nothing, the first
  // with rates arranges, and a later one is held.
  void ExpectTheFirstRatesHeld() {
    const std::size_t requested = service().requests().size();
    Deliver(Unrated());
    DeliverDisk(UnratedDisk());
    EXPECT_EQ(service().requests().size(), requested) << "no rates";
    const services::CounterUpdate traffic = Counting(1);
    Deliver(traffic);
    ASSERT_EQ(service().requests().size(), requested + 1);
    EXPECT_EQ(Arranged(), traffic.table->traffic);
    CompleteArrangement();
    const services::DiskCounterUpdate disk = CountingDisk(1);
    DeliverDisk(disk);
    ASSERT_EQ(service().requests().size(), requested + 2);
    EXPECT_EQ(ArrangedDisk(), disk.table);
    CompleteArrangement();
    Deliver(Counting(2));
    DeliverDisk(CountingDisk(2));
    EXPECT_EQ(service().requests().size(), requested + 2) << "held";
    controller().SetFilter(L"mock");
    EXPECT_EQ(Arranged(), traffic.table->traffic);
    EXPECT_EQ(ArrangedDisk(), disk.table);
  }
  // The traffic the last arrangement asked for read.
  [[nodiscard]] std::shared_ptr<const snapshot::ProcessTraffic> Arranged() {
    return service().requests().empty() ? nullptr : service().requests().back().traffic;
  }
};

}  // namespace qi::controllers
