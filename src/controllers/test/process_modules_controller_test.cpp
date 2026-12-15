// ProcessModulesController on a ManualDispatcher with the fake module service: a query per
// selection while visible, none while hidden, another virtual size queried after the rest, another
// process canceling the query in flight, a PID reuse left out, a canceled and a failed
// query, and Stop.

#include "qi/controllers/process_modules_controller.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "fakes.h"
#include "modules_fakes.h"
#include "qi/common/error.h"
#include "qi/common/process_key.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {
namespace {

constexpr ProcessKey kMock{.pid = 120, .create_time = 7};
constexpr ProcessKey kReused{.pid = 120, .create_time = 9};
constexpr ProcessKey kOther{.pid = 240, .create_time = 8};
constexpr std::uint64_t kSnapshot = 10;
constexpr std::uint64_t kSize = 4096;
constexpr std::uint64_t kRests = 10;  // Snapshots past any rest.
constexpr std::uint32_t kErrorAccessDenied = 5;

class FakeProcessModulesView final : public ProcessModulesView {
 public:
  explicit FakeProcessModulesView(ThreadCheck& check) : check_(&check) {}

  void ShowRows(const std::shared_ptr<const std::vector<services::FoundModule>>& rows) override {
    check_->Check("ShowRows");
    rows_ = rows;
  }
  void ShowState(const ProcessModulesState& state) override {
    check_->Check("ShowState");
    state_ = state;
  }

  [[nodiscard]] std::size_t row_count() const { return rows_ ? rows_->size() : 0; }
  [[nodiscard]] const ProcessModulesState& state() const noexcept { return state_; }

 private:
  ThreadCheck* check_;
  std::shared_ptr<const std::vector<services::FoundModule>> rows_;
  ProcessModulesState state_;
};

// A result of one row, of `process`.
[[nodiscard]] services::ModuleSearchResult RowOf(const ProcessKey& process) {
  services::FoundModule row;
  row.row.process = process;
  row.path = L"C:\\mock\\a.dll";
  return services::ModuleSearchResult{
      .rows = std::make_shared<const std::vector<services::FoundModule>>(1, row),
      .modules = 1,
      .processes = 1,
      .failures = {},
      .taken = std::chrono::system_clock::time_point(std::chrono::seconds(1))};
}

class ProcessModulesControllerTest : public ::testing::Test {
 protected:
  void SetUp() override { controller_.Start(); }
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }

  [[nodiscard]] FakeModuleService& service() noexcept { return service_; }
  [[nodiscard]] FakeProcessModulesView& view() noexcept { return view_; }
  [[nodiscard]] ProcessModulesController& controller() noexcept { return controller_; }
  // Completes search `index` (the latest by default) with `result`.
  void Complete(Result<services::ModuleSearchResult> result,
                std::optional<std::size_t> index = {}) {
    service_.Complete(std::move(result), index);
    static_cast<void>(dispatcher_.Drain());
  }

 private:
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeModuleService service_{check_, dispatcher_};
  FakeProcessModulesView view_{check_};
  ProcessModulesController controller_{service_, view_};
};

TEST_F(ProcessModulesControllerTest, AQueryRunsForTheSelectionOnceVisible) {
  controller().Follow(kMock, kSnapshot, kSize);
  EXPECT_TRUE(service().queries().empty());
  controller().SetVisible(true);
  ASSERT_EQ(service().queries().size(), 1U);
  EXPECT_EQ(service().queries().front(), (services::ModuleQuery{.pattern = {},
                                                                .regex = false,
                                                                .pid = kMock.pid,
                                                                .process = {},
                                                                .mapped_views = true,
                                                                .relocated_only = false,
                                                                .failed_processes = true}));
  EXPECT_FALSE(service().busy(0));
  EXPECT_EQ(controller().busy_count(), 0U);
  EXPECT_EQ(view().state().background_count, 1U);
  EXPECT_EQ(view().state().search, SearchState::kSearching);
  Complete(RowOf(kMock));
  EXPECT_EQ(view().row_count(), 1U);
  EXPECT_EQ(view().state().search, SearchState::kDone);
  EXPECT_EQ(view().state().found, 1U);
  EXPECT_EQ(view().state().background_count, 0U);
  EXPECT_TRUE(view().state().enablement.enabled(ProcessModuleCommand::kCopyPath));
  controller().SetVisible(false);
  controller().SetVisible(true);
  EXPECT_EQ(service().queries().size(), 1U) << "the rows are of this process and size";
}

// An idle process keeps its virtual size and is not queried again; another size is queried once
// the rest after the last query has passed. Without a size every snapshot counts as a change.
TEST_F(ProcessModulesControllerTest, AnotherVirtualSizeQueriesAgainAfterTheRest) {
  constexpr std::uint64_t kIdle = kSnapshot + 5;
  constexpr std::uint64_t kGrown = kSnapshot + 6;
  constexpr std::uint64_t kDuring = kSnapshot + 7;
  constexpr std::uint64_t kInsideRest = kSnapshot + 9;
  constexpr std::uint64_t kAfterRest = kSnapshot + 10;
  constexpr std::uint64_t kNext = kSnapshot + 11;
  constexpr std::uint64_t kNextAfterRest = kSnapshot + 13;
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  Complete(RowOf(kMock));
  controller().Follow(kMock, kIdle, kSize);
  EXPECT_EQ(service().queries().size(), 1U) << "idle";
  controller().Follow(kMock, kGrown, 2 * kSize);
  ASSERT_EQ(service().queries().size(), 2U);
  controller().Follow(kMock, kDuring, 3 * kSize);
  EXPECT_EQ(service().queries().size(), 2U) << "one at a time";
  Complete(RowOf(kMock));  // One snapshot arrived during it: a rest of two.
  controller().Follow(kMock, kInsideRest, 3 * kSize);
  EXPECT_EQ(service().queries().size(), 2U) << "inside the rest";
  controller().Follow(kMock, kAfterRest, 3 * kSize);
  EXPECT_EQ(service().queries().size(), 3U);

  controller().Follow(kOther, kNext, std::nullopt);
  Complete(RowOf(kOther));
  EXPECT_EQ(service().queries().size(), 4U);
  controller().Follow(kOther, kNextAfterRest, std::nullopt);
  EXPECT_EQ(service().queries().size(), 5U) << "no size to compare";
}

TEST_F(ProcessModulesControllerTest, AnotherProcessCancelsTheQueryAndAReuseIsLeftOut) {
  controller().SetVisible(true);
  controller().Follow(kOther, kSnapshot, kSize);
  controller().Follow(kMock, kSnapshot, kSize);
  EXPECT_EQ(service().cancels(), 1);
  // Rows the live query would keep: only the generation drops them.
  Complete(RowOf(kMock), 0);
  EXPECT_EQ(view().row_count(), 0U) << "the canceled query's result is dropped";
  EXPECT_EQ(view().state().search, SearchState::kSearching);
  Complete(RowOf(kReused), 1);
  EXPECT_EQ(view().row_count(), 0U) << "another process with the PID";
  EXPECT_EQ(view().state().found, 0U);
  controller().Follow(std::nullopt, kSnapshot, std::nullopt);
  EXPECT_EQ(view().state().process, std::nullopt);
  EXPECT_EQ(view().state().search, SearchState::kIdle);
}

TEST_F(ProcessModulesControllerTest, AHiddenPaneQueriesTheNewestSelectionWhenShown) {
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  Complete(RowOf(kMock));
  controller().SetVisible(false);
  controller().Follow(kOther, kSnapshot + 1, kSize);
  EXPECT_EQ(service().queries().size(), 1U);
  controller().SetVisible(true);
  ASSERT_EQ(service().queries().size(), 2U);
  EXPECT_EQ(service().queries().back().pid, kOther.pid);
}

// A query that ended canceled runs again at once. One that failed says so, keeps the rows shown and
// runs again for another size.
TEST_F(ProcessModulesControllerTest, ACanceledQueryRunsAgainAndAFailedOneKeepsTheRows) {
  const Error failed = Error::Win32(kErrorAccessDenied, L"mock open");
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  Complete(std::unexpected(Error::Win32(services::kErrorCancelled, L"mock cancel")));
  ASSERT_EQ(service().queries().size(), 2U);
  EXPECT_EQ(view().state().search, SearchState::kSearching);
  EXPECT_TRUE(view().state().failure.empty());
  EXPECT_EQ(view().state().background_count, 1U);
  Complete(RowOf(kMock));
  ASSERT_EQ(view().row_count(), 1U);

  controller().Follow(kMock, kSnapshot + kRests, 2 * kSize);
  ASSERT_EQ(service().queries().size(), 3U);
  Complete(std::unexpected(failed));
  EXPECT_EQ(view().state().search, SearchState::kFailed);
  EXPECT_EQ(view().state().failure, failed.ToString());
  EXPECT_EQ(view().state().background_count, 0U);
  EXPECT_EQ(view().row_count(), 1U);
  EXPECT_EQ(service().queries().size(), 3U) << "not again for the same size";
  controller().Follow(kMock, kSnapshot + (2 * kRests), 3 * kSize);
  EXPECT_EQ(service().queries().size(), 4U);
}

TEST_F(ProcessModulesControllerTest, StopCancelsAndDisablesCopyPath) {
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  controller().Stop();
  EXPECT_EQ(service().cancels(), 1);
  EXPECT_FALSE(view().state().enablement.enabled(ProcessModuleCommand::kCopyPath));
  EXPECT_EQ(view().state().search, SearchState::kCanceled);
  Complete(RowOf(kMock));
  EXPECT_EQ(view().row_count(), 0U);
  controller().Follow(kOther, kSnapshot, kSize);
  EXPECT_EQ(service().queries().size(), 1U);
}

}  // namespace
}  // namespace qi::controllers
