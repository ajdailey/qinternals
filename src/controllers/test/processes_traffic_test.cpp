// ProcessesController's share of the counters session (CounterSubscriber::kProcessList): it counts
// while the tab shows, the window is not minimized and the Network column shows; an arrangement
// reads the traffic shown, which a pause freezes, and the first table after a show starts one; the
// session's status reaches the state without a
// notice when unelevated; the enablement table does not change; Stop stops the counting.

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "processes_fixture.h"
#include "qi/common/error.h"
#include "qi/controllers/processes_controller.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_counters_service.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/process_traffic.h"

namespace qi::controllers {
namespace {

using services::CounterStatus;
using services::CounterSubscriber;
using snapshot::ProcessColumn;

constexpr CounterSubscriber kProcesses = CounterSubscriber::kProcessList;

[[nodiscard]] services::CounterUpdate Counting(std::uint64_t rate) {
  auto traffic = std::make_shared<snapshot::ProcessTraffic>();
  traffic->by_pid[kMockProcess.pid] = {.send_rate = rate};
  auto table = std::make_shared<services::NetworkCounterTable>();
  table->traffic = std::move(traffic);
  return {.status = CounterStatus::kCounting,
          .since = std::chrono::system_clock::now(),
          .table = std::move(table)};
}

[[nodiscard]] std::vector<bool> EnabledOf(const ProcessesState& state) {
  std::vector<bool> enabled;
  enabled.reserve(kProcessCommandCount);
  for (std::size_t i = 0; i < kProcessCommandCount; ++i) {
    enabled.push_back(state.enablement.enabled(static_cast<ProcessCommand>(i)));
  }
  return enabled;
}

class ProcessesTrafficTest : public ProcessesControllerTest {
 protected:
  void Deliver(const services::CounterUpdate& update) {
    counters().DeliverCounters(update, kProcesses);
    dispatcher().Drain();
  }
  // The traffic the last arrangement asked for read.
  [[nodiscard]] std::shared_ptr<const snapshot::ProcessTraffic> Arranged() {
    return service().requests().empty() ? nullptr : service().requests().back().traffic;
  }
};

TEST_F(ProcessesTrafficTest, CountsWhileTheTabTheWindowAndTheColumnShow) {
  EXPECT_FALSE(counters().counting(kProcesses)) << "not before Start";
  controller().Start();
  EXPECT_TRUE(counters().counting(kProcesses)) << "the default layout shows Network";
  EXPECT_EQ(controller().state().traffic.status, CounterStatus::kStarting);
  controller().SetVisible(false);
  EXPECT_FALSE(counters().counting(kProcesses));
  EXPECT_EQ(controller().state().traffic.status, CounterStatus::kOff);
  controller().SetVisible(true);
  EXPECT_TRUE(counters().counting(kProcesses));
  controller().SetMinimized(true);
  EXPECT_FALSE(counters().counting(kProcesses));
  controller().SetMinimized(false);
  EXPECT_TRUE(counters().counting(kProcesses));
  const std::array<ProcessColumn, 1> cpu{ProcessColumn::kCpu};
  controller().SetColumns(controller().state().columns.WithShown(cpu));
  EXPECT_FALSE(counters().counting(kProcesses)) << "the column hidden";
  const std::array<ProcessColumn, 2> network{ProcessColumn::kCpu, ProcessColumn::kNetwork};
  controller().SetColumns(controller().state().columns.WithShown(network));
  EXPECT_TRUE(counters().counting(kProcesses));
  EXPECT_EQ(counters().count_stops(kProcesses), 3);
  EXPECT_FALSE(counters().counting(CounterSubscriber::kNetworkList));
}

TEST_F(ProcessesTrafficTest, AnIntervalChangeKeepsCountingAtTheNewInterval) {
  controller().Start();
  controller().SetInterval(services::kUpdateIntervals.back());
  EXPECT_EQ(counters().count_intervals(kProcesses).back(), services::kUpdateIntervals.back());
  EXPECT_EQ(counters().count_stops(kProcesses), 0);
}

// An arrangement reads the traffic shown; paused, that stays the one shown at the pause.
TEST_F(ProcessesTrafficTest, ArrangementsReadTheTrafficShownWhichAPauseFreezes) {
  controller().Start();
  const services::CounterUpdate first = Counting(1);
  Deliver(first);
  ShowPair(Pair(1, {kMockProcess}));
  EXPECT_EQ(Arranged(), first.table->traffic);
  EXPECT_EQ(controller().state().traffic.status, CounterStatus::kCounting);
  controller().TogglePause();
  Deliver(Counting(2));
  controller().SetFilter(L"mock");
  EXPECT_EQ(Arranged(), first.table->traffic) << "paused";
  ASSERT_TRUE(service().CompleteArrange());
  dispatcher().Drain();
  controller().TogglePause();
  const services::CounterUpdate third = Counting(3);
  Deliver(third);
  ShowPair(Pair(2, {kMockProcess}));
  EXPECT_EQ(Arranged(), third.table->traffic);
}

// A show resets the traffic shown: its first table starts an arrangement, so the Network cells do
// not wait for the next pair; a later table does not.
TEST_F(ProcessesTrafficTest, TheFirstTableAfterAShowStartsAnArrangement) {
  controller().Start();
  Deliver(Counting(1));
  ShowPair(Pair(1, {kMockProcess}));
  controller().SetVisible(false);
  service().Publish(Pair(2, {kMockProcess}));
  dispatcher().Drain();
  controller().SetVisible(true);
  EXPECT_EQ(Arranged(), nullptr) << "the held-back pair, before any table";
  ASSERT_TRUE(service().CompleteArrange());
  dispatcher().Drain();
  const std::size_t requested = service().requests().size();
  const services::CounterUpdate second = Counting(2);
  Deliver(second);
  EXPECT_EQ(service().requests().size(), requested + 1);
  EXPECT_EQ(Arranged(), second.table->traffic);
  ASSERT_TRUE(service().CompleteArrange());
  dispatcher().Drain();
  Deliver(Counting(3));
  EXPECT_EQ(service().requests().size(), requested + 1) << "not the first table";
  controller().SetMinimized(true);
  controller().SetMinimized(false);
  const services::CounterUpdate fourth = Counting(4);
  Deliver(fourth);
  EXPECT_EQ(service().requests().size(), requested + 2) << "a restore";
  EXPECT_EQ(Arranged(), fourth.table->traffic);
}

TEST_F(ProcessesTrafficTest, UnelevatedTheStatusShowsWithoutANotice) {
  controller().Start();
  const std::vector<bool> enabled = EnabledOf(controller().state());
  Deliver({.status = CounterStatus::kAdministrator});
  EXPECT_EQ(controller().state().traffic.status, CounterStatus::kAdministrator);
  EXPECT_TRUE(notices().notices().empty());
  EXPECT_EQ(EnabledOf(controller().state()), enabled) << "no command follows the counters";
  Deliver({.status = CounterStatus::kUnavailable,
           .error = Error::Win32(kErrorAccessDenied, L"StartTraceW")});
  EXPECT_EQ(notices().notices().size(), 1U);
  EXPECT_EQ(EnabledOf(controller().state()), enabled);
}

TEST_F(ProcessesTrafficTest, StopStopsCountingAndAppliesNothingMore) {
  controller().Start();
  controller().Stop();
  EXPECT_FALSE(counters().counting(kProcesses));
  EXPECT_EQ(counters().count_stops(kProcesses), 1);
  Deliver(Counting(1));
  EXPECT_EQ(controller().state().traffic.status, CounterStatus::kStarting);
}

}  // namespace
}  // namespace qi::controllers
