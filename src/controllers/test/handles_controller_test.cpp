// HandlesController on a ManualDispatcher with a fake service and view: batches appended, a
// replaced search dropped, cancel, failure, pattern checks, Refresh, Auto-refresh, the sort, the
// enablement table, Stop, the room reserved for the rows, and calls off the controller thread.

#include "qi/controllers/handles_controller.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

#include "fakes.h"
#include "handles_fakes.h"
#include "qi/common/error.h"
#include "qi/services/handle_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint64_t kMockHandle = 0x44;
constexpr std::uint32_t kMockPid = 8;
constexpr std::size_t kMockTotal = 9;

[[nodiscard]] services::FoundHandle Row(std::wstring name) {
  services::FoundHandle row;
  row.handle = kMockHandle;
  row.type = L"File";
  row.nt_name = name;
  row.name = std::move(name);
  return row;
}

[[nodiscard]] services::HandleSearchResult SearchResult(std::size_t searched) {
  return services::HandleSearchResult{
      .snapshot = searched,
      .searched = searched,
      .found = 0,
      .pending_io = 1,
      .types = {L"File", L"Key"},
      .taken = std::chrono::system_clock::time_point(std::chrono::seconds(1))};
}

[[nodiscard]] std::vector<bool> EnabledOf(const HandlesState& state) {
  std::vector<bool> enabled;
  enabled.reserve(kHandleCommandCount);
  for (std::size_t i = 0; i < kHandleCommandCount; ++i) {
    enabled.push_back(state.enablement.enabled(static_cast<HandleCommand>(i)));
  }
  return enabled;
}

[[nodiscard]] std::vector<bool> AllBut(std::initializer_list<HandleCommand> off) {
  std::vector<bool> enabled(kHandleCommandCount, true);
  for (const HandleCommand command : off) {
    enabled.at(static_cast<std::size_t>(command)) = false;
  }
  return enabled;
}

class HandlesControllerTest : public ::testing::Test {
 protected:
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }

  [[nodiscard]] test_support::ManualDispatcher& dispatcher() noexcept { return dispatcher_; }
  [[nodiscard]] FakeHandleService& service() noexcept { return service_; }
  [[nodiscard]] FakeHandlesView& view() noexcept { return view_; }
  [[nodiscard]] HandlesController& controller() noexcept { return controller_; }

 private:
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeHandleService service_{check_, dispatcher_};
  FakeHandlesView view_{check_};
  HandlesController controller_{service_, view_};
};

TEST_F(HandlesControllerTest, StartShowsTheEnablementTable) {
  controller().Start();
  ASSERT_EQ(view().states().size(), 1U);
  EXPECT_EQ(EnabledOf(view().states().back()),
            AllBut({HandleCommand::kCancel, HandleCommand::kRefresh}));
  EXPECT_EQ(view().states().back().search, SearchState::kIdle);
}

TEST_F(HandlesControllerTest, ASearchAppendsItsBatchesAndEndsDone) {
  controller().Start();
  controller().SetPattern(L"mock");
  controller().SetType(L"File");
  controller().SetUnnamed(true);
  controller().SetProcess(kMockPid, L"svc");
  controller().Search();
  ASSERT_EQ(service().queries().size(), 1U);
  EXPECT_EQ(service().queries().front(), (services::HandleQuery{.pattern = L"mock",
                                                                .regex = false,
                                                                .type = L"File",
                                                                .unnamed = true,
                                                                .pid = 8,
                                                                .process = L"svc"}));
  EXPECT_TRUE(service().busy(0));
  EXPECT_EQ(controller().busy_count(), 1U);
  EXPECT_EQ(controller().state().search, SearchState::kSearching);
  EXPECT_EQ(EnabledOf(controller().state()), AllBut({}));

  service().PostBatch({.rows = {Row(L"C:\\mock\\a")}, .done = 3, .total = kMockTotal});
  service().PostBatch({.rows = {Row(L"C:\\mock\\b")}, .done = kMockTotal, .total = kMockTotal});
  service().Complete(SearchResult(kMockTotal));
  dispatcher().Drain();
  ASSERT_EQ(controller().rows().size(), 2U);
  EXPECT_EQ(view().rows(), controller().rows());
  const HandlesState& state = controller().state();
  EXPECT_EQ(state.search, SearchState::kDone);
  EXPECT_EQ(state.found, 2U);
  EXPECT_EQ(state.done, 9U);
  EXPECT_EQ(state.pending_io, 1U);
  EXPECT_EQ(state.types, (std::vector<std::wstring>{L"File", L"Key"}));
  EXPECT_TRUE(state.taken);
  EXPECT_EQ(state.busy_count, 0U);
  EXPECT_EQ(EnabledOf(state), AllBut({HandleCommand::kCancel}));
}

// A second search cancels the first; the first one's batch and result are dropped.
TEST_F(HandlesControllerTest, ASearchOverAnotherDropsTheOlderResults) {
  controller().Start();
  controller().Search();
  controller().Search();
  EXPECT_EQ(service().cancels(), 1);
  EXPECT_EQ(view().replacements(), 2);
  service().PostBatch({.rows = {Row(L"old")}, .done = 1, .total = 1}, 0);
  service().Complete(std::unexpected(Error::Win32(services::kErrorCancelled, L"mock")), 0);
  dispatcher().Drain();
  EXPECT_TRUE(controller().rows().empty());
  EXPECT_EQ(controller().state().search, SearchState::kSearching);
  EXPECT_EQ(controller().busy_count(), 1U);
  service().PostBatch({.rows = {Row(L"new")}, .done = 1, .total = 1});
  service().Complete(SearchResult(1));
  dispatcher().Drain();
  ASSERT_EQ(controller().rows().size(), 1U);
  EXPECT_EQ(controller().rows().front().name, L"new");
  EXPECT_EQ(controller().state().busy_count, 0U);
}

TEST_F(HandlesControllerTest, CancelKeepsTheRowsAndAFailureSaysWhy) {
  controller().Start();
  controller().Search();
  service().PostBatch({.rows = {Row(L"kept")}, .done = 1, .total = kMockTotal});
  dispatcher().Drain();
  controller().Cancel();
  EXPECT_EQ(service().cancels(), 1);
  service().Complete(std::unexpected(Error::Win32(services::kErrorCancelled, L"mock")));
  dispatcher().Drain();
  EXPECT_EQ(controller().state().search, SearchState::kCanceled);
  EXPECT_EQ(controller().rows().size(), 1U);

  controller().Search();
  service().Complete(std::unexpected(Error::Win32(kErrorAccessDenied, L"mock table")));
  dispatcher().Drain();
  EXPECT_EQ(controller().state().search, SearchState::kFailed);
  EXPECT_EQ(controller().state().failure, L"mock table: Win32 error 5 (0x00000005)");
  EXPECT_EQ(controller().state().busy_count, 0U);
}

TEST_F(HandlesControllerTest, ARefusedPatternDisablesSearch) {
  controller().Start();
  controller().SetPattern(L"(mock");
  EXPECT_FALSE(controller().state().pattern_error);
  controller().SetRegex(true);
  ASSERT_TRUE(controller().state().pattern_error);
  EXPECT_EQ(EnabledOf(controller().state()),
            AllBut({HandleCommand::kSearch, HandleCommand::kCancel, HandleCommand::kRefresh,
                    HandleCommand::kFindInModules}));
  controller().Search();
  EXPECT_TRUE(service().queries().empty());
  controller().SetPattern(L"mock");
  EXPECT_FALSE(controller().state().pattern_error);
  controller().SetNtPaths(true);
  EXPECT_TRUE(controller().state().nt_paths);
}

TEST_F(HandlesControllerTest, StopDisablesEverythingAndDropsLaterResults) {
  controller().Start();
  controller().Search();
  controller().Stop();
  EXPECT_EQ(service().cancels(), 1);
  EXPECT_EQ(EnabledOf(controller().state()), std::vector<bool>(kHandleCommandCount, false));
  EXPECT_EQ(controller().state().search, SearchState::kCanceled);
  service().PostBatch({.rows = {Row(L"late")}, .done = 1, .total = 1});
  service().Complete(SearchResult(1));
  dispatcher().Drain();
  EXPECT_TRUE(controller().rows().empty());
  EXPECT_EQ(controller().busy_count(), 0U);
  controller().Search();
  EXPECT_EQ(service().queries().size(), 1U);
  controller().Stop();
}

// Refresh runs the query of the rows shown, not the one being edited.
TEST_F(HandlesControllerTest, RefreshRunsTheQueryOfTheRowsShown) {
  controller().Start();
  controller().SetPattern(L"shown");
  controller().Search();
  service().Complete(SearchResult(0));
  dispatcher().Drain();
  controller().SetPattern(L"edited");
  controller().Refresh();
  ASSERT_EQ(service().queries().size(), 2U);
  EXPECT_EQ(service().queries().back().pattern, L"shown");
  EXPECT_TRUE(service().busy(1));
  EXPECT_EQ(view().replacements(), 2);
}

// Auto-refresh ticks only while the tab shows, skips a tick while a search runs, and its rows
// replace the shown ones when it completes; it never raises the busy count.
TEST_F(HandlesControllerTest, AutoRefreshRunsWhileVisibleAndReplacesTheRowsAtTheEnd) {
  constexpr std::chrono::seconds kInterval{5};
  controller().Start();
  controller().Search();
  service().PostBatch({.rows = {Row(L"old")}, .done = 1, .total = 1});
  service().Complete(SearchResult(1));
  dispatcher().Drain();
  controller().SetAutoRefresh(kInterval);
  EXPECT_EQ(controller().state().auto_refresh, kInterval);
  EXPECT_EQ(service().timers(), 0U) << "the tab is hidden";

  controller().SetVisible(true);
  ASSERT_EQ(service().timers(), 1U);
  EXPECT_EQ(service().period(0), kInterval);
  ASSERT_EQ(service().queries().size(), 2U) << "shown again: a refresh at once";
  EXPECT_FALSE(service().busy(1));
  EXPECT_EQ(controller().busy_count(), 0U);
  EXPECT_EQ(controller().state().background_count, 1U);
  service().PostBatch({.rows = {Row(L"new")}, .done = 1, .total = 1});
  dispatcher().Drain();
  ASSERT_EQ(view().rows().size(), 1U);
  EXPECT_EQ(view().rows().front().name, L"old") << "kept until the refresh completes";
  service().Fire();
  dispatcher().Drain();
  EXPECT_EQ(service().queries().size(), 2U) << "a tick during a search starts none";
  service().Complete(SearchResult(1));
  dispatcher().Drain();
  ASSERT_EQ(view().rows().size(), 1U);
  EXPECT_EQ(view().rows().front().name, L"new");
  EXPECT_EQ(controller().rows(), view().rows());
  EXPECT_EQ(service().discarded(), 2) << "the first search's empty rows, then the replaced ones";

  service().Fire();
  dispatcher().Drain();
  EXPECT_EQ(service().queries().size(), 3U);
  controller().SetVisible(false);
  EXPECT_FALSE(service().running(0));
  constexpr std::chrono::seconds kNotOffered{7};
  controller().SetAutoRefresh(kNotOffered);
  EXPECT_EQ(controller().state().auto_refresh, kInterval) << "not one of the choices";
}

// A sort waits for the search, runs on the service, and runs again for the NT form.
TEST_F(HandlesControllerTest, TheSortRunsAfterTheSearchAndForTheNtForm) {
  controller().Start();
  controller().SortBy(services::HandleColumn::kName);
  EXPECT_EQ(service().sorts(), 0U) << "no rows";
  controller().Search();
  service().PostBatch({.rows = {Row(L"b"), Row(L"a")}, .done = 2, .total = 2});
  dispatcher().Drain();
  controller().SortBy(services::HandleColumn::kName);
  EXPECT_EQ(service().sorts(), 0U) << "the search runs";
  ASSERT_TRUE(controller().state().order);
  EXPECT_TRUE(controller().state().order.value_or(services::HandleOrder{}).descending)
      << "the second click on Name";
  service().Complete(SearchResult(2));
  dispatcher().Drain();
  ASSERT_EQ(service().sorts(), 1U);
  EXPECT_TRUE(service().sort_busy(0));
  EXPECT_EQ(controller().busy_count(), 1U);
  service().CompleteSort(std::vector<std::uint32_t>{1, 0});
  dispatcher().Drain();
  EXPECT_EQ(view().order(), (std::vector<std::uint32_t>{1, 0}));
  EXPECT_EQ(controller().state().busy_count, 0U);

  controller().SetNtPaths(true);
  ASSERT_EQ(service().sorts(), 2U);
  EXPECT_TRUE(service().sort_order(1).nt_paths);
  controller().SortBy(services::HandleColumn::kPid);
  ASSERT_EQ(service().sorts(), 3U);
  EXPECT_EQ(service().sort_order(2),
            (services::HandleOrder{
                .column = services::HandleColumn::kPid, .descending = false, .nt_paths = true}));
}

// A sort result that arrives after a new search, or after an Auto-refresh replaced the rows, is
// dropped: its indexes are of rows no longer shown.
TEST_F(HandlesControllerTest, ASortOfReplacedRowsIsDropped) {
  constexpr std::chrono::seconds kInterval{5};
  controller().Start();
  controller().Search();
  service().PostBatch({.rows = {Row(L"b"), Row(L"a")}, .done = 2, .total = 2});
  service().Complete(SearchResult(2));
  dispatcher().Drain();
  controller().SortBy(services::HandleColumn::kName);
  ASSERT_EQ(service().sorts(), 1U);
  controller().Search();
  service().CompleteSort(std::vector<std::uint32_t>{1, 0}, 0);
  dispatcher().Drain();
  EXPECT_TRUE(view().order().empty()) << "the sort of the first search's rows";

  service().PostBatch({.rows = {Row(L"d"), Row(L"c")}, .done = 2, .total = 2});
  service().Complete(SearchResult(2));
  dispatcher().Drain();
  ASSERT_EQ(service().sorts(), 2U);
  controller().SetAutoRefresh(kInterval);
  controller().SetVisible(true);  // An Auto-refresh at once.
  service().PostBatch({.rows = {Row(L"f"), Row(L"e")}, .done = 2, .total = 2});
  service().Complete(SearchResult(2));
  dispatcher().Drain();
  ASSERT_EQ(service().sorts(), 3U);
  EXPECT_FALSE(service().sort_busy(2)) << "the sort after an Auto-refresh";
  service().CompleteSort(std::vector<std::uint32_t>{1, 0}, 1);
  dispatcher().Drain();
  EXPECT_TRUE(view().order().empty()) << "the sort of the rows the Auto-refresh replaced";
  service().CompleteSort(std::vector<std::uint32_t>{1, 0}, 2);
  dispatcher().Drain();
  EXPECT_EQ(view().order(), (std::vector<std::uint32_t>{1, 0}));
}

// An Auto-refresh leaves a header click's sort of the rows shown running, and its own rows show
// with their order in one task.
TEST_F(HandlesControllerTest, AnAutoRefreshLeavesASortAloneAndShowsItsRowsSorted) {
  constexpr std::chrono::seconds kInterval{5};
  controller().Start();
  controller().Search();
  service().PostBatch({.rows = {Row(L"b"), Row(L"a")}, .done = 2, .total = 2});
  service().Complete(SearchResult(2));
  dispatcher().Drain();
  controller().SortBy(services::HandleColumn::kName);
  ASSERT_EQ(service().sorts(), 1U);
  controller().SetAutoRefresh(kInterval);
  controller().SetVisible(true);  // An Auto-refresh at once.
  ASSERT_EQ(service().queries().size(), 2U);
  EXPECT_EQ(service().sort_cancels(), 0);
  service().CompleteSort(std::vector<std::uint32_t>{1, 0});
  dispatcher().Drain();
  EXPECT_EQ(view().order(), (std::vector<std::uint32_t>{1, 0}));

  const int replaced = view().replacements();
  const int orders = view().orders_alone();
  service().PostBatch({.rows = {Row(L"d"), Row(L"c")}, .done = 2, .total = 2});
  service().Complete(SearchResult(2));
  dispatcher().Drain();
  EXPECT_EQ(view().replacements(), replaced) << "not shown before their order";
  ASSERT_EQ(service().sorts(), 2U);
  service().CompleteSort(std::vector<std::uint32_t>{1, 0});
  dispatcher().Drain();
  EXPECT_EQ(view().replacements(), replaced + 1);
  EXPECT_EQ(view().orders_alone(), orders) << "with the rows, not after them";
  ASSERT_EQ(view().rows().size(), 2U);
  EXPECT_EQ(view().rows().front().name, L"d");
  EXPECT_EQ(view().order(), (std::vector<std::uint32_t>{1, 0}));
}

// Hiding the tab (another tab, a minimized window) stops an Auto-refresh in flight; the rows shown
// stay, and showing it again refreshes at once.
TEST_F(HandlesControllerTest, HidingStopsAnAutoRefreshInFlight) {
  constexpr std::chrono::seconds kInterval{5};
  controller().Start();
  controller().Search();
  service().PostBatch({.rows = {Row(L"kept")}, .done = 1, .total = 1});
  service().Complete(SearchResult(1));
  dispatcher().Drain();
  controller().SetAutoRefresh(kInterval);
  controller().SetVisible(true);
  ASSERT_EQ(service().queries().size(), 2U);
  const int discarded = service().discarded();
  controller().SetVisible(false);
  EXPECT_EQ(service().cancels(), 1);
  EXPECT_EQ(service().discarded(), discarded + 1);
  EXPECT_EQ(controller().state().search, SearchState::kDone);
  EXPECT_FALSE(service().running(0));
  service().Complete(std::unexpected(Error::Win32(services::kErrorCancelled, L"mock")));
  dispatcher().Drain();
  EXPECT_EQ(controller().state().search, SearchState::kDone) << "the cancel's result is dropped";
  ASSERT_EQ(view().rows().size(), 1U);
  controller().SetVisible(true);
  EXPECT_EQ(service().queries().size(), 3U);
}

// The first batch reserves room for every handle the search names: later batches move no row.
TEST_F(HandlesControllerTest, BatchesAppendWithoutMovingTheRows) {
  constexpr std::size_t kNamed = 10000;
  constexpr std::size_t kBatches = 50;
  controller().Start();
  controller().Search();
  service().PostBatch({.rows = {Row(L"C:\\mock\\0")}, .done = 1, .total = kNamed});
  dispatcher().Drain();
  ASSERT_EQ(controller().rows().size(), 1U);
  const services::FoundHandle* first = controller().rows().data();
  EXPECT_GE(controller().rows().capacity(), kNamed);
  for (std::size_t i = 1; i < kBatches; ++i) {
    service().PostBatch({.rows = {Row(std::format(L"C:\\mock\\{}", i)), Row(L"C:\\mock\\x")},
                         .done = i + 1,
                         .total = kNamed});
  }
  dispatcher().Drain();  // Before the completion, which gives a small result's room back.
  EXPECT_EQ(controller().rows().size(), (2 * kBatches) - 1);
  EXPECT_EQ(controller().rows().data(), first) << "no batch moved the rows";
}

// A completed result of few rows gives back the room reserved for every handle named, for a search
// and for an Auto-refresh.
TEST_F(HandlesControllerTest, ASmallResultGivesBackItsRoom) {
  constexpr std::size_t kNamed = 10000;
  constexpr std::chrono::seconds kInterval{5};
  controller().Start();
  controller().Search();
  service().PostBatch({.rows = {Row(L"a")}, .done = 1, .total = kNamed});
  service().Complete(SearchResult(kNamed));
  dispatcher().Drain();
  EXPECT_LT(controller().rows().capacity(), kNamed) << "Search";
  controller().SetAutoRefresh(kInterval);
  controller().SetVisible(true);
  ASSERT_EQ(service().queries().size(), 2U);
  service().PostBatch({.rows = {Row(L"b")}, .done = 1, .total = kNamed});
  service().Complete(SearchResult(kNamed));
  dispatcher().Drain();
  ASSERT_EQ(view().rows().size(), 1U);
  EXPECT_EQ(view().rows().front().name, L"b");
  EXPECT_LT(controller().rows().capacity(), kNamed) << "Auto-refresh";
}

}  // namespace
}  // namespace qi::controllers
