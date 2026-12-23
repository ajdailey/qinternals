// ModulesController on a ManualDispatcher with a fake service and view: one search's rows, a
// replaced search dropped, cancel, failure, the pattern check, the filters, Refresh, Auto-refresh,
// the sort, a pattern from the Handles tab, the enablement table and Stop.

#include "qi/controllers/modules_controller.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fakes.h"
#include "modules_fakes.h"
#include "qi/common/expected.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kMockPid = 8;
constexpr std::chrono::seconds kInterval{5};  // One of kAutoRefreshIntervals.
constexpr std::chrono::seconds kNotOffered{7};

class FakeModulesView final : public ModulesView {
 public:
  explicit FakeModulesView(ThreadCheck& check) : check_(&check) {}

  void ShowRows(const std::shared_ptr<const std::vector<services::FoundModule>>& rows,
                const std::vector<std::uint32_t>& order) override {
    check_->Check("ShowRows");
    rows_ = rows;
    order_ = order;
    ++replacements_;
  }
  void ShowOrder(const std::vector<std::uint32_t>& order) override {
    check_->Check("ShowOrder");
    order_ = order;
    ++orders_alone_;
  }
  void ShowState(const ModulesState& state) override {
    check_->Check("ShowState");
    states_.push_back(state);
  }

  [[nodiscard]] const std::shared_ptr<const std::vector<services::FoundModule>>& rows() const {
    return rows_;
  }
  [[nodiscard]] const std::vector<std::uint32_t>& order() const noexcept { return order_; }
  // The ShowOrder calls.
  [[nodiscard]] int orders_alone() const noexcept { return orders_alone_; }
  [[nodiscard]] int replacements() const noexcept { return replacements_; }
  [[nodiscard]] const std::vector<ModulesState>& states() const noexcept { return states_; }

 private:
  ThreadCheck* check_;
  std::shared_ptr<const std::vector<services::FoundModule>> rows_;
  std::vector<std::uint32_t> order_;
  int replacements_ = 0;
  int orders_alone_ = 0;
  std::vector<ModulesState> states_;
};

[[nodiscard]] services::ModuleSearchResult Found(std::size_t rows) {
  auto found = std::make_shared<std::vector<services::FoundModule>>(rows);
  return services::ModuleSearchResult{
      .rows = std::move(found),
      .modules = rows,
      .processes = 2,
      .failures = {services::ModuleFailure{.process = {.pid = kMockPid, .create_time = 1},
                                           .process_name = L"mock.exe",
                                           .error = L"mock error"}},
      .system_views = {.unnamed = 2},
      .taken = std::chrono::system_clock::time_point(std::chrono::seconds(1))};
}

[[nodiscard]] std::vector<bool> EnabledOf(const ModulesState& state) {
  std::vector<bool> enabled;
  enabled.reserve(kModuleCommandCount);
  for (std::size_t i = 0; i < kModuleCommandCount; ++i) {
    enabled.push_back(state.enablement.enabled(static_cast<ModuleCommand>(i)));
  }
  return enabled;
}

[[nodiscard]] std::vector<bool> AllBut(std::initializer_list<ModuleCommand> off) {
  std::vector<bool> enabled(kModuleCommandCount, true);
  for (const ModuleCommand command : off) {
    enabled.at(static_cast<std::size_t>(command)) = false;
  }
  return enabled;
}

class ModulesControllerTest : public ::testing::Test {
 protected:
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }
  // A completed search of `rows` rows.
  void Show(std::size_t rows) {
    controller_.Search();
    service_.Complete(Found(rows));
    static_cast<void>(dispatcher_.Drain());
  }
  [[nodiscard]] test_support::ManualDispatcher& dispatcher() noexcept { return dispatcher_; }
  [[nodiscard]] FakeModuleService& service() noexcept { return service_; }
  [[nodiscard]] FakeModulesView& view() noexcept { return view_; }
  [[nodiscard]] ModulesController& controller() noexcept { return controller_; }

 private:
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeModuleService service_{check_, dispatcher_};
  FakeModulesView view_{check_};
  ModulesController controller_{service_, view_};
};

TEST_F(ModulesControllerTest, ASearchShowsItsRowsAndFailures) {
  controller().Start();
  controller().SetProcess(kMockPid, {});
  controller().SetPattern(L"mock");
  controller().Search();
  ASSERT_EQ(service().queries().size(), 1U);
  EXPECT_EQ(service().queries().front().pid, kMockPid);
  EXPECT_EQ(service().queries().front().pattern, L"mock");
  EXPECT_EQ(controller().state().search, SearchState::kSearching);
  EXPECT_EQ(controller().state().busy_count, 1U);
  EXPECT_TRUE(controller().state().enablement.enabled(ModuleCommand::kCancel));
  service().Complete(Found(3));
  dispatcher().Drain();
  ASSERT_NE(view().rows(), nullptr);
  EXPECT_EQ(view().rows()->size(), 3U);
  const ModulesState& state = controller().state();
  EXPECT_EQ(state.search, SearchState::kDone);
  EXPECT_EQ(state.found, 3U);
  EXPECT_EQ(state.processes, 2U);
  ASSERT_EQ(state.failures.size(), 1U);
  EXPECT_EQ(state.failures.front().error, L"mock error");
  EXPECT_EQ(state.system_views.unnamed, 2U);
  EXPECT_EQ(state.busy_count, 0U);
  EXPECT_FALSE(state.enablement.enabled(ModuleCommand::kCancel));
}

TEST_F(ModulesControllerTest, ASearchOverAnotherDropsTheOlderResult) {
  controller().Start();
  controller().Search();
  controller().Search();
  EXPECT_EQ(service().cancels(), 1);
  service().Complete(Found(1), 0);
  dispatcher().Drain();
  EXPECT_EQ(view().rows(), nullptr);
  EXPECT_EQ(controller().state().search, SearchState::kSearching);
  service().Complete(Found(2), 1);
  dispatcher().Drain();
  ASSERT_NE(view().rows(), nullptr);
  EXPECT_EQ(view().rows()->size(), 2U);
}

TEST_F(ModulesControllerTest, CancelAndFailureEndTheSearch) {
  controller().Start();
  controller().Search();
  controller().Cancel();
  EXPECT_EQ(service().cancels(), 1);
  service().Complete(std::unexpected(Error::Win32(services::kErrorCancelled, L"canceled")));
  dispatcher().Drain();
  EXPECT_EQ(controller().state().search, SearchState::kCanceled);
  EXPECT_TRUE(controller().state().failure.empty());
  controller().Search();
  service().Complete(std::unexpected(Error::Win32(kErrorAccessDenied, L"mock")));
  dispatcher().Drain();
  EXPECT_EQ(controller().state().search, SearchState::kFailed);
  EXPECT_EQ(controller().state().failure, Error::Win32(kErrorAccessDenied, L"mock").ToString());
}

TEST_F(ModulesControllerTest, ARefusedPatternDisablesSearch) {
  controller().Start();
  controller().SetPattern(L"a(");
  EXPECT_FALSE(controller().state().pattern_error.has_value());
  controller().SetRegex(true);
  EXPECT_TRUE(controller().state().pattern_error.has_value());
  EXPECT_FALSE(controller().state().enablement.enabled(ModuleCommand::kSearch));
  controller().Search();
  EXPECT_TRUE(service().queries().empty());
  controller().SetRegex(false);
  EXPECT_TRUE(controller().state().enablement.enabled(ModuleCommand::kSearch));
}

TEST_F(ModulesControllerTest, StopDisablesEveryCommandAndDropsTheResult) {
  controller().Start();
  controller().Search();
  controller().Stop();
  EXPECT_EQ(controller().state().search, SearchState::kCanceled);
  for (std::size_t i = 0; i < kModuleCommandCount; ++i) {
    EXPECT_FALSE(controller().state().enablement.enabled(static_cast<ModuleCommand>(i)));
  }
  service().Complete(Found(1));
  dispatcher().Drain();
  EXPECT_EQ(view().rows(), nullptr);
  controller().Search();
  EXPECT_EQ(service().queries().size(), 1U);
}

TEST_F(ModulesControllerTest, StartShowsTheEnablementTable) {
  controller().Start();
  ASSERT_EQ(view().states().size(), 1U);
  EXPECT_EQ(
      EnabledOf(view().states().back()),
      AllBut({ModuleCommand::kUnverifiedOnly, ModuleCommand::kCancel, ModuleCommand::kRefresh}));
  controller().Search();
  EXPECT_EQ(EnabledOf(controller().state()),
            AllBut({ModuleCommand::kUnverifiedOnly, ModuleCommand::kRefresh}));
  service().Complete(Found(1));
  dispatcher().Drain();
  EXPECT_EQ(EnabledOf(controller().state()),
            AllBut({ModuleCommand::kUnverifiedOnly, ModuleCommand::kCancel}));
  controller().SetRegex(true);
  controller().SetPattern(L"(");
  EXPECT_EQ(
      EnabledOf(controller().state()),
      AllBut({ModuleCommand::kUnverifiedOnly, ModuleCommand::kCancel, ModuleCommand::kSearch}));
}

// The filters are the query's, on as the controller was made with; Refresh runs the query of the
// rows shown, not the one being edited.
TEST_F(ModulesControllerTest, TheFiltersGoWithTheQueryAndRefreshRepeatsIt) {
  ModulesController filtered(
      service(), view(),
      {.pattern = {}, .pid = std::nullopt, .process = {}, .failed_processes = true});
  filtered.Start();
  EXPECT_TRUE(filtered.state().query.mapped_views) << "on by default";
  EXPECT_FALSE(filtered.state().query.relocated_only);
  filtered.SetMappedViews(false);
  filtered.SetRelocatedOnly(true);
  filtered.Search();
  EXPECT_FALSE(service().queries().back().mapped_views);
  EXPECT_TRUE(service().queries().back().relocated_only);
  EXPECT_TRUE(service().queries().back().failed_processes);
  service().Complete(Found(1));
  dispatcher().Drain();
  filtered.SetMappedViews(true);
  filtered.SetPattern(L"edited");
  filtered.Refresh();
  ASSERT_EQ(service().queries().size(), 2U);
  EXPECT_EQ(service().queries().back(), service().queries().front());
  EXPECT_TRUE(service().busy(1));
}

// The rows shown stay during a search; the replaced ones go to a worker.
TEST_F(ModulesControllerTest, ACanceledSearchKeepsTheRowsAndAReplacedResultIsDiscarded) {
  controller().Start();
  Show(3);
  controller().Search();
  EXPECT_EQ(view().replacements(), 1);
  controller().Cancel();
  service().Complete(std::unexpected(Error::Win32(services::kErrorCancelled, L"canceled")));
  dispatcher().Drain();
  EXPECT_EQ(view().rows()->size(), 3U);
  EXPECT_EQ(controller().state().found, 3U);
  EXPECT_EQ(service().discarded(), 0);
  Show(2);
  EXPECT_EQ(view().rows()->size(), 2U);
  EXPECT_EQ(service().discarded(), 1);
}

// A header click sorts the rows shown on a worker, busy; later searches bring their rows sorted.
TEST_F(ModulesControllerTest, ASortOrdersTheRowsAndTheNextSearchArrivesSorted) {
  const std::vector<std::uint32_t> descending{1, 0};
  controller().Start();
  Show(2);
  EXPECT_TRUE(view().order().empty());
  controller().SortBy(services::ModuleColumn::kPath);
  controller().SortBy(services::ModuleColumn::kPath);
  ASSERT_EQ(service().sort_orders().size(), 2U);
  EXPECT_FALSE(service().sort_orders().front().descending);
  EXPECT_TRUE(service().sort_orders().back().descending);
  EXPECT_EQ(service().sort_cancels(), 1);
  EXPECT_EQ(controller().state().busy_count, 2U);
  service().CompleteSort(std::vector<std::uint32_t>{0, 1}, 0);
  dispatcher().Drain();
  EXPECT_TRUE(view().order().empty()) << "the first click's order is stale";
  service().CompleteSort(descending);
  dispatcher().Drain();
  EXPECT_EQ(view().order(), descending);
  EXPECT_EQ(controller().state().busy_count, 0U);

  controller().Search();
  EXPECT_EQ(service().orders().back(), controller().state().order);
  services::ModuleSearchResult result = Found(2);
  result.order = descending;
  service().Complete(std::move(result));
  dispatcher().Drain();
  EXPECT_EQ(view().order(), descending);
  EXPECT_EQ(view().orders_alone(), 1) << "with the rows, not after them";
  EXPECT_EQ(service().sort_orders().size(), 2U) << "no sort of its own";

  // Another order chosen during a search sorts its rows before they show.
  const int replaced = view().replacements();
  controller().Search();
  controller().SortBy(services::ModuleColumn::kSize);
  EXPECT_EQ(service().sort_orders().size(), 3U) << "the rows shown";
  service().Complete(Found(2));
  dispatcher().Drain();
  ASSERT_EQ(service().sort_orders().size(), 4U) << "the rows that arrived";
  EXPECT_EQ(service().sort_orders().back().column, services::ModuleColumn::kSize);
  controller().SetNtPaths(true);
  EXPECT_EQ(service().sort_orders().size(), 4U) << "paths do not move a sort by size";
  EXPECT_EQ(view().replacements(), replaced) << "not shown before their order";
  EXPECT_EQ(controller().state().search, SearchState::kSearching);
  service().CompleteSort(std::vector<std::uint32_t>{0, 1});
  dispatcher().Drain();
  EXPECT_EQ(view().replacements(), replaced + 1);
  EXPECT_EQ(view().order(), (std::vector<std::uint32_t>{0, 1}));
  EXPECT_EQ(view().orders_alone(), 1) << "with the rows";
  EXPECT_EQ(controller().state().search, SearchState::kDone);
  service().CompleteSort(descending, 2);
  dispatcher().Drain();
  EXPECT_EQ(view().order(), (std::vector<std::uint32_t>{0, 1})) << "the sort of the old rows";
  EXPECT_EQ(controller().state().busy_count, 0U);
}

// Only while the tab is visible, continuous, reusing System's views for one interval, and at once
// when it shows again; hiding stops one in flight.
TEST_F(ModulesControllerTest, AutoRefreshRunsWhileVisible) {
  controller().Start();
  controller().SetAutoRefresh(kInterval);
  EXPECT_EQ(service().timers(), 0U) << "hidden";
  controller().SetVisible(true);
  ASSERT_EQ(service().timers(), 1U);
  service().Fire();
  dispatcher().Drain();
  EXPECT_TRUE(service().queries().empty()) << "no rows to refresh yet";
  Show(1);
  service().Fire();
  dispatcher().Drain();
  ASSERT_EQ(service().queries().size(), 2U);
  EXPECT_EQ(service().queries().front().views_reuse, std::chrono::milliseconds{0});
  EXPECT_EQ(service().queries().back().views_reuse, kInterval) << "System's views for one period";
  EXPECT_FALSE(service().busy(1));
  EXPECT_EQ(controller().state().busy_count, 0U);
  EXPECT_EQ(controller().state().background_count, 1U);
  service().Fire();
  dispatcher().Drain();
  EXPECT_EQ(service().queries().size(), 2U) << "one at a time";
  controller().SetVisible(false);
  EXPECT_FALSE(service().running(0));
  EXPECT_EQ(service().cancels(), 1);
  EXPECT_EQ(controller().state().search, SearchState::kDone);
  service().Complete(Found(4));
  dispatcher().Drain();
  EXPECT_EQ(view().rows()->size(), 1U) << "the stale generation is dropped";
  controller().SetVisible(true);
  EXPECT_EQ(service().queries().size(), 3U) << "shown again";
  service().Complete(Found(2));
  dispatcher().Drain();
  EXPECT_EQ(view().rows()->size(), 2U);
  controller().SetAutoRefresh(kNotOffered);
  EXPECT_EQ(controller().state().auto_refresh, kInterval) << "not one offered";
}

// A failed process's Path cell is its reason, so neither command takes it.
TEST(ModuleRowCommandsTest, ARowOffersWhatItHas) {
  services::FoundModule row;
  row.path = L"\\Device\\MockVolume\\a.dll";
  EXPECT_TRUE(CommandsOf(row).copy_path);
  EXPECT_FALSE(CommandsOf(row).open_file_location) << "no file the shell takes";
  row.file = L"C:\\mock\\a.dll";
  EXPECT_TRUE(CommandsOf(row).open_file_location);
  row.failure = L"mock open";
  EXPECT_FALSE(CommandsOf(row).copy_path);
  EXPECT_FALSE(CommandsOf(row).open_file_location);
  EXPECT_FALSE(CommandsOf({}).copy_path) << "no path";
}

// The Handles tab's pattern becomes the Find bar's and is searched at once, unless refused.
TEST_F(ModulesControllerTest, SearchForTakesAPatternAndSearches) {
  controller().Start();
  controller().SearchFor(L"^mock", true);
  ASSERT_EQ(service().queries().size(), 1U);
  EXPECT_EQ(service().queries().back().pattern, L"^mock");
  EXPECT_TRUE(service().queries().back().regex);
  EXPECT_TRUE(service().busy(0));
  EXPECT_EQ(controller().state().query.pattern, L"^mock");
  controller().SearchFor(L"(", true);
  EXPECT_EQ(service().queries().size(), 1U);
  EXPECT_TRUE(controller().state().pattern_error.has_value());
}

}  // namespace
}  // namespace qi::controllers
