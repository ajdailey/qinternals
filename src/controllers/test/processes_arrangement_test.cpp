// ProcessesController's arrangements: one at a time, the newest pair and choices waiting, a user
// change busy and superseding, pause, a hidden tab and shutdown.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <new>

#include "processes_fixture.h"
#include "qi/common/error.h"
#include "qi/controllers/processes_controller.h"
#include "qi/history/published.h"
#include "qi/snapshot/arranged_rows.h"

namespace qi::controllers {
namespace {

using snapshot::ProcessColumn;
using snapshot::ProcessOrder;

TEST_F(ProcessesControllerTest, AnAmbientPairIsArrangedAndShown) {
  controller().Start();
  const history::Latest first = Pair(1, {kMockProcess});
  service().Publish(first);
  dispatcher().Drain();
  ASSERT_EQ(service().arranging(), 1U);
  EXPECT_FALSE(service().arranging_busy()) << "continuous";
  EXPECT_EQ(service().requests().back().processes, first.processes);
  EXPECT_EQ(service().requests().back().names.idle, L"mock idle");
  EXPECT_TRUE(view().shown().empty()) << "the rows arrive through the dispatcher";

  // Two pairs meanwhile: one arrangement waits, and takes the newer pair.
  service().Publish(Pair(2, {kMockProcess}));
  const history::Latest third = Pair(3, {kOtherProcess});
  service().Publish(third);
  dispatcher().Drain();
  EXPECT_EQ(service().arranging(), 1U) << "one at a time";
  EXPECT_EQ(service().arrange_cancels(), 0) << "a later pair does not supersede the one in flight";
  service().CompleteArrange();
  dispatcher().Drain();
  ASSERT_EQ(view().shown().size(), 1U);
  EXPECT_EQ(view().shown().back()->processes, first.processes) << "the same immutable snapshot";
  ASSERT_EQ(service().requests().size(), 2U);
  EXPECT_EQ(service().requests().back().processes, third.processes);
  service().CompleteArrange();
  dispatcher().Drain();
  ASSERT_EQ(view().shown().size(), 2U);
  EXPECT_EQ(view().shown().back()->processes, third.processes);
  for (const ProcessesState& state : view().states()) {
    EXPECT_EQ(state.busy_count, 0U);
  }
  EXPECT_EQ(controller().busy_count(), 0U);

  // An older pair (a Refresh Now's, delivered late) never replaces a newer one.
  service().Publish(first);
  dispatcher().Drain();
  EXPECT_EQ(service().arranging(), 0U);
}

// Each user change: busy while its arrangement runs, the result in flight dropped, the request
// with the new choice.
TEST_F(ProcessesControllerTest, AUserChangeIsBusyAndSupersedes) {
  controller().Start();
  ShowPair(Pair(1, {kMockProcess}));
  EXPECT_EQ(view().shown().size(), 1U);

  controller().SetFilter(L"mo");
  EXPECT_TRUE(service().arranging_busy());
  EXPECT_EQ(controller().state().busy_count, 1U);
  EXPECT_EQ(controller().state().filter, L"mo");
  // A second change before the first result: that result is dropped and the newest choices run.
  controller().SetFilter(L"mock");
  controller().TogglePseudoRows();
  EXPECT_EQ(service().arrange_cancels(), 2);
  EXPECT_EQ(controller().busy_count(), 2U) << "the canceled one until it delivers, and the queued";
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_EQ(view().shown().size(), 1U) << "the older choice's rows are not shown";
  ASSERT_EQ(service().arranging(), 1U);
  EXPECT_EQ(service().requests().back().filter, L"mock");
  EXPECT_FALSE(service().requests().back().show_pseudo_rows);
  EXPECT_EQ(controller().state().busy_count, 1U);
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_EQ(view().shown().size(), 2U);
  EXPECT_EQ(controller().state().busy_count, 0U);

  controller().SortBy(ProcessColumn::kCpu);
  EXPECT_TRUE(service().arranging_busy());
  EXPECT_EQ(service().requests().back().order.column, ProcessColumn::kCpu);
  service().CompleteArrange();
  dispatcher().Drain();
  controller().ShowTree();
  EXPECT_TRUE(service().arranging_busy());
  EXPECT_EQ(service().requests().back().order, ProcessOrder{});
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_EQ(controller().state().busy_count, 0U);

  // No change, no work.
  const std::size_t requests = service().requests().size();
  controller().ShowTree();
  controller().SetFilter(L"mock");
  EXPECT_EQ(service().requests().size(), requests);
}

// A user change behind an ambient arrangement drops that result too, and stays busy until its own
// rows show; a pair arriving meanwhile joins the queued request.
TEST_F(ProcessesControllerTest, AUserChangeBehindAnAmbientArrangementTakesTheNewestPair) {
  controller().Start();
  service().Publish(Pair(1, {kMockProcess}));
  dispatcher().Drain();
  controller().SetFilter(L"mock");
  EXPECT_EQ(controller().state().busy_count, 1U);
  const history::Latest second = Pair(2, {kOtherProcess});
  service().Publish(second);
  dispatcher().Drain();
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_TRUE(view().shown().empty());
  ASSERT_EQ(service().requests().size(), 2U);
  EXPECT_TRUE(service().arranging_busy());
  EXPECT_EQ(service().requests().back().processes, second.processes);
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_EQ(view().shown().size(), 1U);
  EXPECT_EQ(controller().state().busy_count, 0U);
}

TEST_F(ProcessesControllerTest, AFailedArrangementKeepsTheRowsAndTheNextPairArranges) {
  controller().Start();
  ShowPair(Pair(1));
  controller().SetFilter(L"mock");
  service().CompleteArrange(Error::Win32(kErrorAccessDenied, L"mock arrange"));
  dispatcher().Drain();
  EXPECT_EQ(view().shown().size(), 1U);
  EXPECT_EQ(controller().state().busy_count, 0U);
  ShowPair(Pair(2));
  EXPECT_EQ(view().shown().size(), 2U);
}

TEST_F(ProcessesControllerTest, PausedChangesReArrangeTheFrozenPair) {
  controller().Start();
  const history::Latest frozen = Pair(1, {kMockProcess});
  ShowPair(frozen);
  controller().TogglePause();
  service().Publish(Pair(2, {kOtherProcess}));
  dispatcher().Drain();
  EXPECT_EQ(service().arranging(), 0U) << "no new pair while paused";
  controller().SetFilter(L"mock");
  EXPECT_EQ(service().requests().back().processes, frozen.processes);
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_EQ(view().shown().back()->processes, frozen.processes);
}

// A hidden tab arranges nothing; showing it arranges the newest pair with the newest choices.
TEST_F(ProcessesControllerTest, AHiddenTabArrangesWhenItShows) {
  controller().Start();
  controller().SetVisible(false);
  service().Publish(Pair(1));
  const history::Latest newest = Pair(2);
  service().Publish(newest);
  dispatcher().Drain();
  controller().SortBy(ProcessColumn::kPid);
  EXPECT_EQ(service().requests().size(), 0U);
  EXPECT_EQ(controller().state().busy_count, 0U);
  controller().SetVisible(true);
  ASSERT_EQ(service().requests().size(), 1U);
  EXPECT_EQ(service().requests().back().processes, newest.processes);
  EXPECT_EQ(service().requests().back().order.column, ProcessColumn::kPid);
  service().CompleteArrange();
  dispatcher().Drain();
  // Nothing held back: hiding and showing asks for nothing.
  controller().SetVisible(false);
  controller().SetVisible(true);
  EXPECT_EQ(service().requests().size(), 1U);
}

// A choice queued behind an arrangement when the tab hides: it does not start while hidden, and
// showing the tab runs it, paused or not.
TEST_F(ProcessesControllerTest, AQueuedChoiceWaitsForAHiddenTab) {
  controller().Start();
  ShowPair(Pair(1, {kMockProcess}));
  controller().TogglePause();
  controller().SetFilter(L"mo");
  controller().SetFilter(L"mock");
  controller().SetVisible(false);
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_EQ(service().arranging(), 0U) << "hidden: the queued choice waits";
  EXPECT_EQ(controller().state().busy_count, 0U);
  controller().SetVisible(true);
  ASSERT_EQ(service().arranging(), 1U) << "shown: it runs";
  EXPECT_EQ(service().requests().back().filter, L"mock");
}

// A submission that throws after its task was queued: its completion applies nothing and ends no
// later arrangement.
TEST_F(ProcessesControllerTest, AThrowingSubmissionsCompletionIsNotAwaited) {
  controller().Start();
  ShowPair(Pair(1, {kMockProcess}));
  service().ThrowAfterNextArrange();
  EXPECT_THROW(controller().SetFilter(L"mo"), std::bad_alloc);
  controller().SetFilter(L"mock");
  ASSERT_EQ(service().arranging(), 1U);
  dispatcher().Drain();  // The failed submission's completion.
  EXPECT_EQ(view().shown().size(), 1U);
  service().Publish(Pair(2, {kMockProcess}));
  dispatcher().Drain();
  EXPECT_EQ(service().arranging(), 1U) << "the second one is still in flight: one at a time";
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_EQ(view().shown().size(), 2U);
}

TEST_F(ProcessesControllerTest, TheDestructorCancelsItsOperations) {
  controller().Start();
  controller().RefreshNow();
  service().Publish(Pair(1));
  dispatcher().Drain();
  ASSERT_EQ(service().arranging(), 1U);
  DestroyController();
  EXPECT_EQ(service().cancels(), 1);
  EXPECT_EQ(service().arrange_cancels(), 1);
}

// Cancel belongs to Refresh Now: an arrangement alone does not enable it.
TEST_F(ProcessesControllerTest, AnArrangementLeavesCancelOff) {
  controller().Start();
  ShowPair(Pair(1));
  controller().SetFilter(L"mock");
  EXPECT_EQ(controller().state().busy_count, 1U);
  EXPECT_FALSE(controller().state().enablement.enabled(ProcessCommand::kCancel));
}

// An arrangement in flight and one queued behind it when the controller stops: nothing shows, and
// the queued one never starts.
TEST_F(ProcessesControllerTest, StopDropsAPendingArrangement) {
  controller().Start();
  service().Publish(Pair(1));
  dispatcher().Drain();
  controller().SetFilter(L"mock");
  controller().Stop();
  EXPECT_EQ(service().arrange_cancels(), 2);
  const std::size_t calls = view().calls();
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_EQ(view().calls(), calls);
  EXPECT_EQ(service().requests().size(), 1U);
  EXPECT_EQ(controller().busy_count(), 0U);
  controller().SetFilter(L"later");
  controller().TogglePseudoRows();
  controller().SetVisible(false);
  EXPECT_EQ(view().calls(), calls);
}

}  // namespace
}  // namespace qi::controllers
