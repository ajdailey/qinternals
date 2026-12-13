// ProcessHandlesController on a ManualDispatcher with the fake handle service: a query per
// selection while visible, none while hidden, a new snapshot queried after the rest, another
// process canceling the query in flight, a PID reuse left out, Stop, and calls off the controller
// thread.

#include "qi/controllers/process_handles_controller.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "fakes.h"
#include "handles_fakes.h"
#include "qi/common/process_key.h"
#include "qi/services/handle_service.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {
namespace {

constexpr ProcessKey kMock{.pid = 120, .create_time = 7};
constexpr ProcessKey kReused{.pid = 120, .create_time = 9};
constexpr ProcessKey kOther{.pid = 240, .create_time = 8};
constexpr std::uint64_t kSnapshot = 10;
constexpr std::uint32_t kCount = 40;

class FakeProcessHandlesView final : public ProcessHandlesView {
 public:
  explicit FakeProcessHandlesView(ThreadCheck& check) : check_(&check) {}

  void ShowRows(const std::shared_ptr<const std::vector<services::FoundHandle>>& rows) override {
    check_->Check("ShowRows");
    rows_ = rows;
  }
  void ShowState(const ProcessHandlesState& state) override {
    check_->Check("ShowState");
    state_ = state;
  }

  [[nodiscard]] std::size_t row_count() const { return rows_ ? rows_->size() : 0; }
  [[nodiscard]] const ProcessHandlesState& state() const noexcept { return state_; }

 private:
  ThreadCheck* check_;
  std::shared_ptr<const std::vector<services::FoundHandle>> rows_;
  ProcessHandlesState state_;
};

[[nodiscard]] services::FoundHandle RowOf(const ProcessKey& process) {
  services::FoundHandle row;
  row.process = process;
  row.type = L"Event";
  row.name = L"\\BaseNamedObjects\\mockEvent";
  row.nt_name = row.name;
  return row;
}

[[nodiscard]] services::HandleSearchResult Done() {
  return services::HandleSearchResult{
      .snapshot = 1,
      .searched = 1,
      .found = 1,
      .pending_io = 0,
      .types = {},
      .taken = std::chrono::system_clock::time_point(std::chrono::seconds(1))};
}

class ProcessHandlesControllerTest : public ::testing::Test {
 protected:
  void SetUp() override { controller_.Start(); }
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }

  [[nodiscard]] test_support::ManualDispatcher& dispatcher() noexcept { return dispatcher_; }
  [[nodiscard]] FakeHandleService& service() noexcept { return service_; }
  [[nodiscard]] FakeProcessHandlesView& view() noexcept { return view_; }
  [[nodiscard]] ProcessHandlesController& controller() noexcept { return controller_; }

 private:
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeHandleService service_{check_, dispatcher_};
  FakeProcessHandlesView view_{check_};
  ProcessHandlesController controller_{service_, view_};
};

// Hidden, a selection starts nothing; shown, it queries that PID with the unnamed handles, never
// busy, and the rows of a process that reused the PID are left out.
TEST_F(ProcessHandlesControllerTest, AQueryRunsForTheSelectionOnceVisible) {
  controller().Follow(kMock, kSnapshot, kCount);
  EXPECT_TRUE(service().queries().empty());
  controller().SetVisible(true);
  ASSERT_EQ(service().queries().size(), 1U);
  EXPECT_EQ(service().queries().front().pid, kMock.pid);
  EXPECT_TRUE(service().queries().front().unnamed);
  EXPECT_FALSE(service().busy(0));
  EXPECT_EQ(controller().busy_count(), 0U);
  EXPECT_EQ(controller().background_count(), 1U);
  EXPECT_EQ(view().state().search, SearchState::kSearching);
  service().PostBatch({.rows = {RowOf(kMock), RowOf(kReused)}, .done = 2, .total = 2});
  service().Complete(Done());
  dispatcher().Drain();
  EXPECT_EQ(view().row_count(), 1U);
  EXPECT_EQ(view().state().search, SearchState::kDone);
  EXPECT_EQ(view().state().found, 1U);
  EXPECT_EQ(view().state().background_count, 0U);
  EXPECT_TRUE(view().state().enablement.enabled(ProcessHandleCommand::kCopyName));

  controller().Follow(kMock, kSnapshot, kCount);
  controller().SetVisible(false);
  controller().SetVisible(true);
  EXPECT_EQ(service().queries().size(), 1U) << "the rows are of this process and count";
}

// The same process is queried again only for another handle count, and only once a rest as long
// as the last query (in snapshots, plus one) has passed; a change during a query waits.
TEST_F(ProcessHandlesControllerTest, ACountChangeQueriesAgainAfterARestAsLongAsTheQuery) {
  constexpr std::uint64_t kInsideRest = kSnapshot + 5;
  constexpr std::uint64_t kAfterRest = kSnapshot + 6;
  constexpr std::uint64_t kIdle = kSnapshot + 9;
  constexpr std::uint64_t kLater = kSnapshot + 10;
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kCount);
  controller().Follow(kMock, kSnapshot + 1, kCount + 1);
  controller().Follow(kMock, kSnapshot + 2, kCount + 1);
  EXPECT_EQ(service().queries().size(), 1U) << "a query runs";
  service().Complete(Done());  // Two snapshots arrived during it: a rest of three.
  dispatcher().Drain();
  controller().Follow(kMock, kInsideRest, kCount + 1);
  EXPECT_EQ(service().queries().size(), 1U) << "inside the rest";
  controller().Follow(kMock, kAfterRest, kCount + 1);
  ASSERT_EQ(service().queries().size(), 2U) << "the rest passed, another count";
  service().Complete(Done());
  dispatcher().Drain();
  controller().Follow(kMock, kIdle, kCount + 1);
  EXPECT_EQ(service().queries().size(), 2U) << "the same count: an idle process";
  controller().Follow(kMock, kLater, kCount + 2);
  EXPECT_EQ(service().queries().size(), 3U);
}

// Hidden (a minimized window or another tab), a change starts nothing; shown again, the pane
// queries for the newest selection at once.
TEST_F(ProcessHandlesControllerTest, AHiddenPaneQueriesTheNewestSelectionWhenShown) {
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kCount);
  service().Complete(Done());
  dispatcher().Drain();
  controller().SetVisible(false);
  controller().Follow(kOther, kSnapshot + 1, kCount);
  controller().Follow(kOther, kSnapshot + 2, kCount + 1);
  EXPECT_EQ(service().queries().size(), 1U);
  controller().SetVisible(true);
  ASSERT_EQ(service().queries().size(), 2U);
  EXPECT_EQ(service().queries().back().pid, kOther.pid);
}

// Another process cancels the query in flight, whose rows are dropped, and clears the rows.
TEST_F(ProcessHandlesControllerTest, AnotherProcessCancelsTheQueryAndClearsTheRows) {
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kCount);
  service().PostBatch({.rows = {RowOf(kMock)}, .done = 1, .total = 1});
  service().Complete(Done());
  dispatcher().Drain();
  ASSERT_EQ(view().row_count(), 1U);
  controller().Follow(kOther, kSnapshot, kCount);
  ASSERT_EQ(service().queries().size(), 2U);
  EXPECT_EQ(service().queries().back().pid, kOther.pid);
  EXPECT_EQ(view().row_count(), 0U);

  controller().Follow(kMock, kSnapshot, kCount);
  EXPECT_EQ(service().cancels(), 1);
  // The canceled kOther query's batch and result, of rows the live query would keep: only the
  // generation drops them.
  service().PostBatch({.rows = {RowOf(kMock)}, .done = 1, .total = 1}, 1);
  service().Complete(Done(), 1);
  dispatcher().Drain();
  EXPECT_EQ(view().row_count(), 0U) << "the canceled query's result is dropped";
  EXPECT_EQ(view().state().search, SearchState::kSearching) << "the live query still runs";
  service().PostBatch({.rows = {RowOf(kMock)}, .done = 1, .total = 1}, 2);
  service().Complete(Done(), 2);
  dispatcher().Drain();
  EXPECT_EQ(view().row_count(), 1U);
  controller().Follow(std::nullopt, kSnapshot, kCount);
  EXPECT_EQ(view().state().process, std::nullopt);
  EXPECT_EQ(view().state().search, SearchState::kIdle);
}

TEST_F(ProcessHandlesControllerTest, StopCancelsAndDisablesCopyName) {
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kCount);
  controller().Stop();
  EXPECT_EQ(service().cancels(), 1);
  EXPECT_FALSE(view().state().enablement.enabled(ProcessHandleCommand::kCopyName));
  EXPECT_EQ(view().state().search, SearchState::kCanceled);
  service().Complete(Done());
  dispatcher().Drain();
  EXPECT_EQ(view().row_count(), 0U);
  controller().Follow(kOther, kSnapshot, kCount);
  EXPECT_EQ(service().queries().size(), 1U);
}

}  // namespace
}  // namespace qi::controllers
