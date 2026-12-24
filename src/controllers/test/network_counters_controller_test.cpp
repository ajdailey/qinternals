// NetworkController's counters (CounterTracker) on a ManualDispatcher with the fake service
// and view: the session runs only while the list is visible and each show starts a new one; an
// update of an earlier show is dropped; unavailable sends one notice per show and is tried again
// at the next; unelevated shows the reason; paused freezes the first table with rates and its lost
// count while the session runs and shows none once it fails; an interval change keeps the session;
// a hidden list never counts; a counters update arranges nothing; Stop.

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "fakes.h"
#include "network_fakes.h"
#include "qi/common/error.h"
#include "qi/controllers/network_controller.h"
#include "qi/controllers/notice.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {
namespace {

using services::CounterStatus;
using services::CounterUpdate;

constexpr std::chrono::milliseconds kInterval{2000};
constexpr std::chrono::milliseconds kOtherInterval{1000};
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint64_t kLost = 4;
constexpr std::chrono::system_clock::time_point kSince{std::chrono::seconds{1'700'000'000}};

[[nodiscard]] Counters Table() { return std::make_shared<const services::NetworkCounterTable>(); }

// A table before the session's first rate interval has ended.
[[nodiscard]] Counters UnratedTable() {
  auto table = std::make_shared<services::NetworkCounterTable>();
  table->rates_known = false;
  return table;
}

[[nodiscard]] CounterUpdate Counting(Counters table, std::uint64_t lost = 0) {
  return {.status = CounterStatus::kCounting,
          .since = kSince,
          .table = std::move(table),
          .events_lost = lost};
}

[[nodiscard]] Snapshot SnapshotOf(std::uint64_t sequence) {
  auto snapshot = std::make_shared<snapshot::EndpointSnapshot>();
  snapshot->sequence = sequence;
  return snapshot;
}

[[nodiscard]] CounterUpdate Unavailable() {
  return {.status = CounterStatus::kUnavailable,
          .error = Error::Win32(kErrorAccessDenied, L"StartTraceW")};
}

// Every member is public: the tests reach the fakes.
class NetworkCountersControllerTest : public ::testing::Test {
 public:
  void TearDown() override { EXPECT_TRUE(check_.TakeViolations().empty()); }

  // A started controller, visible unless `visible` is false.
  [[nodiscard]] std::unique_ptr<NetworkController> Make(bool visible = true) {
    auto controller = std::make_unique<NetworkController>(
        service_, counters_, view_, notices_, choices_, kInterval,
        services::NetworkViewChoice{.resolve = false});
    controller->Start();
    controller->SetVisible(visible);
    return controller;
  }
  void Deliver(CounterUpdate update) {
    counters_.DeliverCounters(std::move(update));
    static_cast<void>(dispatcher_.Drain());
  }
  // Delivers `snapshot` and shows the arrangement it starts.
  void Show(const Snapshot& snapshot) {
    service_.Deliver(snapshot);
    static_cast<void>(dispatcher_.Drain());
    service_.CompleteArrange(service_.requests().size() - 1);
    static_cast<void>(dispatcher_.Drain());
  }

  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeNetworkService service_{check_, dispatcher_};
  FakeCountersService counters_{check_, dispatcher_};
  FakeNetworkView view_{check_};
  FakeNotices notices_{check_};
  FakeNetworkChoices choices_{check_};
};

TEST_F(NetworkCountersControllerTest, TheSessionRunsWhileVisibleAndAHideStopsIt) {
  const auto controller = Make();
  EXPECT_TRUE(counters_.counting());
  EXPECT_EQ(counters_.count_intervals(), std::vector<std::chrono::milliseconds>{kInterval});
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kStarting);
  const Counters table = Table();
  Deliver(Counting(table));
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kCounting);
  EXPECT_EQ(controller->state().counters.since, kSince);
  ASSERT_FALSE(view_.counters().empty());
  EXPECT_EQ(view_.counters().back(), table);

  controller->SetVisible(false);
  EXPECT_FALSE(counters_.counting());
  EXPECT_EQ(counters_.count_stops(), 1);
  EXPECT_EQ(controller->state().counters, CounterState{});
  EXPECT_EQ(view_.counters().back(), nullptr);
}

TEST_F(NetworkCountersControllerTest, EachShowStartsANewSessionAndDropsTheLastOnesUpdates) {
  const auto controller = Make();
  counters_.DeliverCounters(Counting(Table()));  // Queued, then the list hides.
  controller->SetVisible(false);
  static_cast<void>(dispatcher_.Drain());
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kOff);
  controller->SetVisible(true);
  EXPECT_EQ(counters_.count_intervals().size(), 2U);
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kStarting);
  Deliver(Counting(Table()));
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kCounting);
}

TEST_F(NetworkCountersControllerTest, UnavailableSendsOneNoticePerShowAndIsTriedAgain) {
  const auto controller = Make();
  Deliver(Unavailable());
  Deliver(Unavailable());
  ASSERT_EQ(notices_.notices().size(), 1U);
  EXPECT_EQ(notices_.notices().at(0).kind, NoticeKind::kCountersUnavailable);
  EXPECT_TRUE(notices_.notices().at(0).warning);
  EXPECT_EQ(notices_.notices().at(0).detail,
            Error::Win32(kErrorAccessDenied, L"StartTraceW").ToString());
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kUnavailable);
  EXPECT_EQ(controller->state().counters.failure, notices_.notices().at(0).detail);

  controller->SetVisible(false);
  controller->SetVisible(true);
  EXPECT_EQ(counters_.count_intervals().size(), 2U);
  Deliver(Unavailable());
  EXPECT_EQ(notices_.notices().size(), 2U);
}

TEST_F(NetworkCountersControllerTest, UnelevatedTheReasonShowsWithoutANotice) {
  const auto controller = Make();
  Deliver({.status = CounterStatus::kAdministrator});
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kAdministrator);
  EXPECT_TRUE(notices_.notices().empty());
}

TEST_F(NetworkCountersControllerTest, PausedFreezesTheTableWhileTheSessionRuns) {
  const auto controller = Make();
  const Counters before = Table();
  Deliver(Counting(before, kLost));
  controller->SetUpdates(UpdateMode::kPaused);
  const Counters during = Table();
  Deliver(Counting(during, 2 * kLost));
  EXPECT_TRUE(counters_.counting());
  EXPECT_EQ(view_.counters().back(), before);
  EXPECT_EQ(controller->state().counters.events_lost, kLost);
  controller->SetUpdates(UpdateMode::kLive);
  EXPECT_EQ(view_.counters().back(), during);
  EXPECT_EQ(controller->state().counters.events_lost, 2 * kLost);
}

// The session starts while paused: its totals and lost count follow it until the first rates,
// which stay.
TEST_F(NetworkCountersControllerTest, ASessionStartedWhilePausedHoldsItsFirstRates) {
  const auto controller = Make(false);
  controller->SetUpdates(UpdateMode::kPaused);
  controller->SetVisible(true);
  for (int i = 0; i < 2; ++i) {
    const Counters unrated = UnratedTable();
    Deliver(Counting(unrated));
    EXPECT_EQ(view_.counters().back(), unrated);
  }
  const Counters rated = Table();
  Deliver(Counting(rated, kLost));
  EXPECT_EQ(view_.counters().back(), rated);
  Deliver(Counting(Table(), 2 * kLost));
  EXPECT_EQ(view_.counters().back(), rated);
  EXPECT_EQ(controller->state().counters.events_lost, kLost);
}

// The list hidden and shown again while paused: the counts, their start and their lost events stay
// those of the pause, not the new session's, until the resume.
TEST_F(NetworkCountersControllerTest, PausedAHideKeepsTheTable) {
  constexpr std::chrono::system_clock::time_point kLater = kSince + std::chrono::hours{1};
  const auto controller = Make();
  const Counters before = Table();
  Deliver(Counting(before, kLost));
  controller->SetUpdates(UpdateMode::kPaused);
  controller->SetVisible(false);
  EXPECT_FALSE(counters_.counting());
  EXPECT_EQ(view_.counters().back(), before);
  controller->SetVisible(true);
  EXPECT_EQ(view_.counters().back(), before);
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kCounting) << "before any update";
  EXPECT_EQ(controller->state().counters.since, kSince);
  EXPECT_EQ(controller->state().counters.events_lost, kLost);
  CounterUpdate during = Counting(Table());
  during.since = kLater;
  Deliver(during);
  EXPECT_EQ(view_.counters().back(), before);
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kCounting);
  EXPECT_EQ(controller->state().counters.since, kSince);
  EXPECT_EQ(controller->state().counters.events_lost, kLost);
  controller->SetUpdates(UpdateMode::kLive);
  EXPECT_EQ(view_.counters().back(), during.table);
  EXPECT_EQ(controller->state().counters.since, kLater);
  EXPECT_EQ(controller->state().counters.events_lost, 0U);
}

TEST_F(NetworkCountersControllerTest, PausedASessionThatFailsShowsNoTable) {
  const auto controller = Make();
  Deliver(Counting(Table()));
  controller->SetUpdates(UpdateMode::kPaused);
  Deliver(Unavailable());
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kUnavailable);
  EXPECT_EQ(view_.counters().back(), nullptr);
}

TEST_F(NetworkCountersControllerTest, AnIntervalChangeKeepsTheSession) {
  const auto controller = Make();
  controller->SetInterval(kOtherInterval);
  EXPECT_EQ(counters_.count_intervals(),
            (std::vector<std::chrono::milliseconds>{kInterval, kOtherInterval}));
  EXPECT_EQ(counters_.count_stops(), 0);
}

TEST_F(NetworkCountersControllerTest, AHiddenListNeverCounts) {
  const auto controller = Make(false);
  controller->RefreshNow();
  EXPECT_TRUE(counters_.count_intervals().empty());
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kOff);
}

// Counters updates between two snapshots and during an arrangement arrange nothing: each snapshot
// is arranged once, against the one shown before it, so a row new or closed in it stays marked
// until the next snapshot shows.
TEST_F(NetworkCountersControllerTest, ACountersUpdateKeepsTheMarksForOneSnapshot) {
  const auto controller = Make();
  Deliver(Counting(Table()));
  const std::vector<Snapshot> snapshots{SnapshotOf(1), SnapshotOf(2), SnapshotOf(3)};
  Show(snapshots.at(0));
  Show(snapshots.at(1));
  const Rows marked = view_.rows().back();
  Deliver(Counting(Table()));
  EXPECT_EQ(service_.requests().size(), 2U) << "a counters update arranges nothing";
  EXPECT_EQ(view_.rows().back(), marked);
  service_.Deliver(snapshots.at(2));
  static_cast<void>(dispatcher_.Drain());
  Deliver(Counting(Table()));  // The arrangement is in flight.
  ASSERT_EQ(service_.requests().size(), 3U);
  service_.CompleteArrange(2);
  static_cast<void>(dispatcher_.Drain());
  for (std::size_t i = 0; i < snapshots.size(); ++i) {
    EXPECT_EQ(service_.requests().at(i).snapshot, snapshots.at(i)) << i;
    EXPECT_EQ(service_.requests().at(i).previous, i == 0 ? nullptr : snapshots.at(i - 1)) << i;
  }
  EXPECT_EQ(view_.rows().size(), snapshots.size());
}

TEST_F(NetworkCountersControllerTest, StopStopsTheSessionAndAppliesNothingMore) {
  const auto controller = Make();
  counters_.DeliverCounters(Counting(Table()));
  controller->Stop();
  static_cast<void>(dispatcher_.Drain());
  EXPECT_EQ(counters_.count_stops(), 1);
  EXPECT_EQ(controller->state().counters.status, CounterStatus::kStarting);
}

}  // namespace
}  // namespace qi::controllers
