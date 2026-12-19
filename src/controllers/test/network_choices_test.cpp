// NetworkController's choices on a ManualDispatcher: the pause the view forwards, the columns and
// the sort saved before they take effect, a sort arranged busy with the counts shown, Resolve
// Addresses saved first, and one notice per new set of tables a snapshot could not read.

#include "qi/services/network_choices.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <vector>

#include "fakes.h"
#include "network_fakes.h"
#include "qi/common/error.h"
#include "qi/controllers/network_controller.h"
#include "qi/controllers/notice.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/network_columns.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {
namespace {

using snapshot::NetworkColumn;
using snapshot::NetworkLayout;

constexpr std::chrono::milliseconds kInterval{2000};
constexpr std::uint32_t kErrorAccessDenied = 5;

[[nodiscard]] Snapshot SnapshotOf(std::uint64_t sequence,
                                  std::vector<snapshot::FamilyFailure> failures = {}) {
  auto snapshot = std::make_shared<snapshot::EndpointSnapshot>();
  snapshot->sequence = sequence;
  snapshot->rows.push_back(snapshot::EndpointRow{});
  snapshot->failures = std::move(failures);
  return snapshot;
}

[[nodiscard]] snapshot::FamilyFailure Failed(snapshot::EndpointFamily family) {
  return {.family = family, .error = Error::Win32(kErrorAccessDenied, L"mock table")};
}

// Every member is public: the tests reach the fakes.
class NetworkChoicesTest : public ::testing::Test {
 public:
  void TearDown() override { EXPECT_TRUE(check_.TakeViolations().empty()); }

  [[nodiscard]] std::unique_ptr<NetworkController> Make(
      const services::NetworkViewChoice& choice = {}) {
    auto controller = std::make_unique<NetworkController>(service_, counters_, view_, notices_,
                                                          choices_, kInterval, choice);
    controller->Start();
    controller->SetVisible(true);
    return controller;
  }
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

TEST_F(NetworkChoicesTest, TheStartChoiceIsTheState) {
  const services::NetworkViewChoice choice{
      .resolve = false,
      .columns = NetworkLayout().WithShown(std::vector{NetworkColumn::kCreated}),
      .order = services::NetworkOrder{.column = NetworkColumn::kPid, .descending = true}};
  const auto controller = Make(choice);
  EXPECT_FALSE(controller->state().resolve);
  EXPECT_EQ(controller->state().columns, choice.columns);
  EXPECT_EQ(controller->state().order, choice.order);
  Show(SnapshotOf(1));
  EXPECT_EQ(service_.requests().at(0).order, choice.order);
  EXPECT_TRUE(choices_.columns().empty()) << "nothing saved at start";
}

TEST_F(NetworkChoicesTest, ThePauseTheViewForwardsHoldsTheSnapshots) {
  const auto controller = Make();
  Show(SnapshotOf(1));
  controller->SetUpdates(UpdateMode::kPaused);
  EXPECT_EQ(controller->state().updates, UpdateMode::kPaused);
  service_.Deliver(SnapshotOf(2));
  static_cast<void>(dispatcher_.Drain());
  EXPECT_EQ(service_.requests().size(), 1U);
  controller->SetUpdates(UpdateMode::kPaused);  // The same mode changes nothing.
  EXPECT_EQ(service_.requests().size(), 1U);
  controller->SetUpdates(UpdateMode::kLive);
  EXPECT_EQ(service_.requests().size(), 2U);
}

TEST_F(NetworkChoicesTest, ColumnsAreSavedThenShown) {
  const auto controller = Make();
  EXPECT_TRUE(controller->state().enablement.enabled(NetworkCommand::kColumns));
  EXPECT_FALSE(controller->state().enablement.enabled(NetworkCommand::kColumnSets))
      << "the sets hold Processes layouts";
  const NetworkLayout wide =
      NetworkLayout().WithShown(std::vector{NetworkColumn::kSendRate, NetworkColumn::kState});
  controller->SetColumns(wide);
  EXPECT_EQ(controller->state().columns, wide);
  ASSERT_EQ(choices_.columns().size(), 1U);
  EXPECT_EQ(choices_.columns().front(), wide);
  controller->SetColumns(wide);
  EXPECT_EQ(choices_.columns().size(), 1U) << "the same columns are not saved again";
  // A save that throws leaves the columns shown.
  choices_.FailNextSave();
  EXPECT_THROW(controller->SetColumns(NetworkLayout()), std::bad_alloc);
  EXPECT_EQ(controller->state().columns, wide);
  controller->SetColumns(wide);
  EXPECT_EQ(choices_.columns().size(), 1U) << "the columns stayed: nothing to save again";
}

TEST_F(NetworkChoicesTest, AHeaderClickSortsBusyWithTheCountsShownAndASecondReverses) {
  const auto controller = Make();
  Show(SnapshotOf(1));
  auto table = std::make_shared<services::NetworkCounterTable>();
  counters_.DeliverCounters({.status = services::CounterStatus::kCounting, .table = table});
  static_cast<void>(dispatcher_.Drain());
  controller->SortBy(NetworkColumn::kSent);
  ASSERT_EQ(service_.requests().size(), 2U);
  EXPECT_TRUE(service_.busy(1));
  EXPECT_EQ(service_.requests().at(1).order,
            (services::NetworkOrder{.column = NetworkColumn::kSent, .descending = false}));
  EXPECT_EQ(service_.requests().at(1).counters, table);
  EXPECT_EQ(controller->state().busy_count, 1U);
  service_.CompleteArrange(1);
  static_cast<void>(dispatcher_.Drain());
  EXPECT_EQ(controller->state().busy_count, 0U);
  controller->SortBy(NetworkColumn::kSent);
  EXPECT_EQ(controller->state().order,
            (services::NetworkOrder{.column = NetworkColumn::kSent, .descending = true}));
  controller->SortBy(NetworkColumn::kPid);
  EXPECT_EQ(controller->state().order,
            (services::NetworkOrder{.column = NetworkColumn::kPid, .descending = false}))
      << "another column starts ascending";
  ASSERT_EQ(choices_.orders().size(), 3U);
  EXPECT_EQ(choices_.orders().back(), controller->state().order);
}

TEST_F(NetworkChoicesTest, ResolveAddressesIsSavedBeforeItIsTaken) {
  const auto controller = Make();
  choices_.FailNextSave();
  EXPECT_THROW(controller->SetResolve(false), std::bad_alloc);
  EXPECT_TRUE(controller->state().resolve);
  controller->SetResolve(false);
  EXPECT_FALSE(controller->state().resolve);
  EXPECT_EQ(choices_.resolves(), std::vector<bool>{false});
}

TEST_F(NetworkChoicesTest, ANewSetOfFailedTablesSendsOneNotice) {
  const auto controller = Make();
  std::uint64_t sequence = 0;
  Show(SnapshotOf(++sequence));
  EXPECT_TRUE(notices_.notices().empty());
  Show(SnapshotOf(++sequence, {Failed(snapshot::EndpointFamily::kTcp6)}));
  ASSERT_EQ(notices_.notices().size(), 1U);
  EXPECT_EQ(notices_.notices().front().kind, NoticeKind::kNetworkTableFailed);
  EXPECT_TRUE(notices_.notices().front().warning);
  EXPECT_EQ(notices_.notices().front().detail,
            Error::Win32(kErrorAccessDenied, L"mock table").ToString());
  Show(SnapshotOf(++sequence, {Failed(snapshot::EndpointFamily::kTcp6)}));
  EXPECT_EQ(notices_.notices().size(), 1U) << "the same table again";
  Show(SnapshotOf(++sequence));
  EXPECT_EQ(notices_.notices().size(), 1U) << "read again: no notice";
  Show(SnapshotOf(++sequence, {Failed(snapshot::EndpointFamily::kTcp6)}));
  EXPECT_EQ(notices_.notices().size(), 2U) << "failed again";
  EXPECT_EQ(controller->state().failures.size(), 1U);
}

}  // namespace
}  // namespace qi::controllers
