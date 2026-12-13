// HandlesController on a ManualDispatcher with a fake service and view: batches appended, a
// replaced search dropped, cancel, failure, pattern checks, the enablement table, Stop, and calls
// off the controller thread.

#include "qi/controllers/handles_controller.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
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
  EXPECT_EQ(EnabledOf(view().states().back()), AllBut({HandleCommand::kCancel}));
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
  EXPECT_EQ(view().clears(), 2);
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
            AllBut({HandleCommand::kSearch, HandleCommand::kCancel}));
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

}  // namespace
}  // namespace qi::controllers
