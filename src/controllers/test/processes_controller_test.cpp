// ProcessesController on a ManualDispatcher with fake services and a fake view: stale generations,
// the busy count on every exit path of Refresh Now, the enablement table, pause, selection, sort,
// the saved choices, shutdown step 1, and calls off the controller thread. Its arrangements are in
// processes_arrangement_test.cpp.

#include "qi/controllers/processes_controller.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "fakes.h"
#include "processes_fixture.h"
#include "qi/common/error.h"
#include "qi/common/process_key.h"
#include "qi/controllers/notice.h"
#include "qi/history/published.h"
#include "qi/services/operation.h"
#include "qi/services/settings_service.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {
namespace {

using snapshot::ProcessColumn;
using snapshot::ProcessLayout;
using snapshot::ProcessOrder;
using snapshot::SortDirection;

// Each command's enabled state, in ProcessCommand order.
[[nodiscard]] std::vector<bool> EnabledOf(const ProcessesState& state) {
  std::vector<bool> enabled;
  enabled.reserve(kProcessCommandCount);
  for (std::size_t i = 0; i < kProcessCommandCount; ++i) {
    enabled.push_back(state.enablement.enabled(static_cast<ProcessCommand>(i)));
  }
  return enabled;
}

// Every command enabled but `off`.
[[nodiscard]] std::vector<bool> AllBut(std::initializer_list<ProcessCommand> off) {
  std::vector<bool> enabled(kProcessCommandCount, true);
  for (const ProcessCommand command : off) {
    enabled.at(static_cast<std::size_t>(command)) = false;
  }
  return enabled;
}

TEST_F(ProcessesControllerTest, StartWatchesAndShowsTheEnablementTable) {
  controller().Start();
  EXPECT_EQ(service().watch_generation(), 1U);
  ASSERT_EQ(view().states().size(), 1U);
  const ProcessesState& state = view().states().back();
  // Every command but Cancel, with no refresh in flight.
  EXPECT_EQ(EnabledOf(state), AllBut({ProcessCommand::kCancel}));
  EXPECT_EQ(state.busy_count, 0U);
  EXPECT_EQ(state.order, ProcessOrder{});
  EXPECT_EQ(state.updates, UpdateMode::kLive);
  controller().Start();
  EXPECT_EQ(service().watch_generation(), 1U) << "a second Start does nothing";
}

// The order and the pseudo-row choice start from the settings, and each change is saved before it
// is taken; the filter is not saved.
TEST_F(ProcessesControllerTest, TheChoicesStartFromAndGoToTheSettings) {
  const ProcessOrder by_cpu{.layout = ProcessLayout::kFlat,
                            .column = ProcessColumn::kCpu,
                            .direction = SortDirection::kDescending};
  services::ProcessesViewChoice saved;
  saved.order = by_cpu;
  saved.show_pseudo_rows = false;
  settings().set_processes_view(saved);
  controller().Start();
  EXPECT_EQ(controller().state().order, by_cpu);
  EXPECT_FALSE(controller().state().show_pseudo_rows);
  controller().TogglePseudoRows();
  saved.show_pseudo_rows = true;
  EXPECT_EQ(settings().processes_view(), saved);
  controller().ShowTree();
  EXPECT_EQ(settings().processes_view(), services::ProcessesViewChoice{});
  controller().SetFilter(L"mock");
  EXPECT_EQ(settings().view_saves(), 2);

  settings().FailNextSave();
  EXPECT_THROW(controller().SortBy(ProcessColumn::kPid), std::bad_alloc);
  controller().SortBy(ProcessColumn::kPid);
  EXPECT_EQ(controller().state().order.direction, SortDirection::kAscending)
      << "the failed click left the choice to repeat";
}

TEST_F(ProcessesControllerTest, AStaleWatchGenerationIsDropped) {
  controller().Start();
  service().Publish(Pair(1), service().watch_generation() - 1);
  dispatcher().Drain();
  EXPECT_EQ(service().arranging(), 0U);
}

TEST_F(ProcessesControllerTest, RefreshNowIsBusyUntilItsCompletion) {
  controller().Start();
  controller().RefreshNow();
  ASSERT_TRUE(service().refresh_pending());
  EXPECT_EQ(controller().busy_count(), 1U);
  // Refresh Now off while one is in flight, and Cancel on.
  EXPECT_EQ(EnabledOf(controller().state()), AllBut({ProcessCommand::kRefreshNow}));
  controller().RefreshNow();
  EXPECT_EQ(service().refreshes(), 1) << "disabled: no second refresh";

  const history::Latest refreshed = Pair(1);
  service().CompleteRefresh(refreshed);
  dispatcher().Drain();
  EXPECT_EQ(controller().busy_count(), 0U);
  EXPECT_EQ(controller().state().busy_count, 0U);
  EXPECT_EQ(EnabledOf(controller().state()), AllBut({ProcessCommand::kCancel}));
  service().CompleteArrange();
  dispatcher().Drain();
  ASSERT_EQ(view().shown().size(), 1U);
  EXPECT_EQ(view().shown().back()->processes, refreshed.processes);
}

TEST_F(ProcessesControllerTest, TheBusyCountReturnsToZeroOnError) {
  controller().Start();
  controller().RefreshNow();
  service().CompleteRefresh(std::unexpected(Error::Win32(kErrorAccessDenied, L"mock refresh")));
  dispatcher().Drain();
  EXPECT_EQ(controller().busy_count(), 0U);
  EXPECT_EQ(controller().state().busy_count, 0U);
  ASSERT_EQ(notices().notices().size(), 1U);
  EXPECT_EQ(notices().notices().front().kind, NoticeKind::kRefreshFailed);
  EXPECT_NE(notices().notices().front().detail.find(L"mock refresh"), std::wstring::npos);
  EXPECT_TRUE(notices().notices().front().warning);
  EXPECT_TRUE(controller().state().enablement.enabled(ProcessCommand::kRefreshNow));
}

// Cancel moves the refresh generation on: a result that finished first is dropped. The busy
// count holds until the canceled operation delivers, then returns to 0.
TEST_F(ProcessesControllerTest, TheBusyCountReturnsToZeroOnCancelAndTheLateResultIsDropped) {
  controller().Start();
  controller().RefreshNow();
  controller().Cancel();
  EXPECT_EQ(service().cancels(), 1);
  EXPECT_EQ(controller().busy_count(), 1U) << "until the operation delivers";
  EXPECT_FALSE(controller().state().enablement.enabled(ProcessCommand::kRefreshNow));
  service().CompleteRefresh(Pair(1));
  dispatcher().Drain();
  EXPECT_EQ(service().arranging(), 0U) << "a stale generation";
  EXPECT_EQ(controller().busy_count(), 0U);
  EXPECT_EQ(controller().state().busy_count, 0U);
  EXPECT_FALSE(controller().state().enablement.enabled(ProcessCommand::kCancel));

  // A canceled run reports ERROR_CANCELLED: no failure notice.
  controller().RefreshNow();
  controller().Cancel();
  service().CompleteRefresh(std::unexpected(Error::Win32(services::kErrorCancelled, L"mock")));
  dispatcher().Drain();
  EXPECT_TRUE(notices().notices().empty());
  EXPECT_EQ(controller().busy_count(), 0U);
}

TEST_F(ProcessesControllerTest, PauseHoldsUpdatesAndResumeShowsTheNewest) {
  controller().Start();
  controller().TogglePause();
  EXPECT_EQ(controller().state().updates, UpdateMode::kPaused);
  service().Publish(Pair(1));
  const history::Latest second = Pair(2);
  service().Publish(second);
  dispatcher().Drain();
  EXPECT_EQ(service().arranging(), 0U);
  controller().TogglePause();
  ASSERT_EQ(service().arranging(), 1U);
  EXPECT_EQ(service().requests().back().processes, second.processes);
  service().CompleteArrange();

  // Refresh Now shows its pair while paused.
  controller().TogglePause();
  controller().RefreshNow();
  const history::Latest third = Pair(3);
  service().CompleteRefresh(third);
  dispatcher().Drain();
  ASSERT_EQ(service().arranging(), 1U);
  EXPECT_EQ(service().requests().back().processes, third.processes);
}

TEST_F(ProcessesControllerTest, TheSelectionIsKeptByKeyUntilItsProcessExits) {
  controller().Start();
  ShowPair(Pair(1, {kMockProcess, kOtherProcess}));
  controller().Select(kMockProcess);
  EXPECT_EQ(controller().state().selection, kMockProcess);
  ShowPair(Pair(2, {kMockProcess}));
  EXPECT_EQ(controller().state().selection, kMockProcess);
  ShowPair(Pair(3, {kOtherProcess}));
  EXPECT_FALSE(controller().state().selection) << "the selected process exited";
}

TEST_F(ProcessesControllerTest, TheProcessHeaderCyclesAscendingDescendingAndTree) {
  controller().Start();
  controller().SortBy(ProcessColumn::kName);
  EXPECT_EQ(controller().state().order, (ProcessOrder{.layout = ProcessLayout::kFlat,
                                                      .column = ProcessColumn::kName,
                                                      .direction = SortDirection::kAscending}));
  controller().SortBy(ProcessColumn::kName);
  EXPECT_EQ(controller().state().order.direction, SortDirection::kDescending);
  controller().SortBy(ProcessColumn::kName);
  EXPECT_EQ(controller().state().order.layout, ProcessLayout::kTree);

  controller().SortBy(ProcessColumn::kCpu);
  controller().SortBy(ProcessColumn::kCpu);
  controller().SortBy(ProcessColumn::kCpu);
  EXPECT_EQ(controller().state().order, (ProcessOrder{.layout = ProcessLayout::kFlat,
                                                      .column = ProcessColumn::kCpu,
                                                      .direction = SortDirection::kAscending}));
  controller().ShowTree();
  EXPECT_EQ(controller().state().order, ProcessOrder{});
}

// Shutdown step 1: every command off, the refresh canceled, the watch stopped, and nothing
// queued applied; the guard of the canceled refresh still lowers the busy count.
TEST_F(ProcessesControllerTest, StopDisablesEveryCommandAndDropsQueuedResults) {
  controller().Start();
  controller().RefreshNow();
  service().Publish(Pair(1));
  controller().Stop();
  EXPECT_EQ(EnabledOf(controller().state()), std::vector<bool>(kProcessCommandCount, false));
  EXPECT_EQ(service().cancels(), 1);
  EXPECT_EQ(service().stops(), 1);
  const std::size_t calls = view().calls();
  service().CompleteRefresh(Pair(2));
  dispatcher().Drain();
  EXPECT_EQ(view().calls(), calls) << "no view call after Stop";
  EXPECT_EQ(controller().busy_count(), 0U);
  EXPECT_EQ(controller().state().busy_count, 1U) << "the count Stop published";

  controller().RefreshNow();
  controller().TogglePause();
  controller().Select(kMockProcess);
  EXPECT_FALSE(service().refresh_pending());
  EXPECT_EQ(view().calls(), calls);
  controller().Stop();
  EXPECT_EQ(service().stops(), 1) << "idempotent";
}

// The Dispatcher closed at step 1 drops the result; the guard is released where the dropped task
// is destroyed.
TEST_F(ProcessesControllerTest, AClosedDispatcherStillLowersTheBusyCount) {
  controller().Start();
  controller().RefreshNow();
  controller().Stop();
  dispatcher().Close();
  service().CompleteRefresh(Pair(1));
  EXPECT_EQ(controller().busy_count(), 0U);
}

TEST_F(ProcessesControllerTest, ADestroyedControllerIgnoresItsQueuedResults) {
  controller().Start();
  controller().RefreshNow();
  service().Publish(Pair(1));
  DestroyController();
  EXPECT_EQ(service().stops(), 1) << "the destructor stops the watch";
  const std::size_t calls = view().calls();
  service().CompleteRefresh(Pair(2));
  dispatcher().Drain();
  EXPECT_EQ(view().calls(), calls);
}

// The detection the fixture's TearDown relies on: a check owned by no thread records every call.
TEST(ThreadCheckTest, ACallOffTheOwnerThreadIsRecorded) {
  ThreadCheck check{std::thread::id()};
  FakeProcessesView view(check);
  test_support::ManualDispatcher dispatcher;
  FakeProcessService service(check, dispatcher);
  view.ShowState(ProcessesState{});
  service.StopWatching();
  EXPECT_EQ(check.TakeViolations(), (std::vector<std::string>{"ShowState", "StopWatching"}));
}

}  // namespace
}  // namespace qi::controllers
