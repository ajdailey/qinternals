// ModulesController on a ManualDispatcher with a fake service and view: one search's rows, a
// replaced search dropped, cancel, failure, the pattern check, the enablement table and Stop.

#include "qi/controllers/modules_controller.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fakes.h"
#include "qi/common/expected.h"
#include "qi/query/regex_error.h"
#include "qi/services/busy.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kMockPid = 8;

class FakeModulesView final : public ModulesView {
 public:
  explicit FakeModulesView(ThreadCheck& check) : check_(&check) {}

  void ShowRows(const std::shared_ptr<const std::vector<services::FoundModule>>& rows) override {
    check_->Check("ShowRows");
    rows_ = rows;
  }
  void ShowState(const ModulesState& state) override {
    check_->Check("ShowState");
    states_.push_back(state);
  }

  [[nodiscard]] const std::shared_ptr<const std::vector<services::FoundModule>>& rows() const {
    return rows_;
  }
  [[nodiscard]] const std::vector<ModulesState>& states() const noexcept { return states_; }

 private:
  ThreadCheck* check_;
  std::shared_ptr<const std::vector<services::FoundModule>> rows_;
  std::vector<ModulesState> states_;
};

// A ModuleService the test drives: Complete posts a search's result through the ManualDispatcher
// as the real service does, the busy guard released first. A pattern containing '(' is refused as
// a regular expression.
class FakeModuleService final : public services::ModuleService {
 public:
  FakeModuleService(ThreadCheck& check, test_support::ManualDispatcher& dispatcher)
      : check_(&check), dispatcher_(&dispatcher) {}

  [[nodiscard]] std::optional<query::RegexError> CheckPattern(std::wstring_view pattern,
                                                              bool regex) const override {
    check_->Check("CheckPattern");
    if (regex && pattern.contains(L'(')) {
      return query::RegexError{.problem = query::RegexProblem::kUnbalancedParenthesis,
                               .offset = pattern.find(L'(')};
    }
    return std::nullopt;
  }
  services::Ticket Search(services::ModuleQuery query, std::uint64_t generation,
                          services::BusyGuard busy,
                          services::Completion<services::ModuleSearchResult> done) override {
    check_->Check("Search");
    queries_.push_back(std::move(query));
    searches_.push_back(
        Pending{.generation = generation, .busy = std::move(busy), .done = std::move(done)});
    return services::Ticket([this] { ++cancels_; });
  }

  // Posts search `index`'s result (the latest by default).
  void Complete(Result<services::ModuleSearchResult> result,
                std::optional<std::size_t> index = {}) {
    Pending& pending = searches_.at(index.value_or(searches_.size() - 1));
    dispatcher_->Post(L"mock result",
                      [busy = std::move(pending.busy), done = std::move(pending.done),
                       generation = pending.generation, outcome = std::move(result)]() mutable {
                        busy.Release();
                        done(generation, std::move(outcome));
                      });
  }

  [[nodiscard]] const std::vector<services::ModuleQuery>& queries() const noexcept {
    return queries_;
  }
  [[nodiscard]] int cancels() const noexcept { return cancels_; }

 private:
  struct Pending {
    std::uint64_t generation = 0;
    services::BusyGuard busy;
    services::Completion<services::ModuleSearchResult> done;
  };

  ThreadCheck* check_;
  test_support::ManualDispatcher* dispatcher_;
  std::vector<services::ModuleQuery> queries_;
  std::vector<Pending> searches_;
  int cancels_ = 0;
};

[[nodiscard]] services::ModuleSearchResult Found(std::size_t rows) {
  auto found = std::make_shared<std::vector<services::FoundModule>>(rows);
  return services::ModuleSearchResult{
      .rows = std::move(found),
      .processes = 2,
      .failures = {services::ModuleFailure{.process = {.pid = kMockPid, .create_time = 1},
                                           .process_name = L"mock.exe",
                                           .error = L"mock error"}},
      .taken = std::chrono::system_clock::time_point(std::chrono::seconds(1))};
}

class ModulesControllerTest : public ::testing::Test {
 protected:
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeModuleService service_{check_, dispatcher_};
  FakeModulesView view_{check_};
  ModulesController controller_{service_, view_};
};

TEST_F(ModulesControllerTest, ASearchShowsItsRowsAndFailures) {
  controller_.Start();
  controller_.SetProcess(kMockPid, {});
  controller_.SetPattern(L"mock");
  controller_.Search();
  ASSERT_EQ(service_.queries().size(), 1U);
  EXPECT_EQ(service_.queries().front().pid, kMockPid);
  EXPECT_EQ(service_.queries().front().pattern, L"mock");
  EXPECT_EQ(controller_.state().search, SearchState::kSearching);
  EXPECT_EQ(controller_.state().busy_count, 1U);
  EXPECT_TRUE(controller_.state().enablement.enabled(ModuleCommand::kCancel));
  service_.Complete(Found(3));
  dispatcher_.Drain();
  ASSERT_NE(view_.rows(), nullptr);
  EXPECT_EQ(view_.rows()->size(), 3U);
  const ModulesState& state = controller_.state();
  EXPECT_EQ(state.search, SearchState::kDone);
  EXPECT_EQ(state.found, 3U);
  EXPECT_EQ(state.processes, 2U);
  ASSERT_EQ(state.failures.size(), 1U);
  EXPECT_EQ(state.failures.front().error, L"mock error");
  EXPECT_EQ(state.busy_count, 0U);
  EXPECT_FALSE(state.enablement.enabled(ModuleCommand::kCancel));
  EXPECT_TRUE(check_.TakeViolations().empty());
}

TEST_F(ModulesControllerTest, ASearchOverAnotherDropsTheOlderResult) {
  controller_.Start();
  controller_.Search();
  controller_.Search();
  EXPECT_EQ(service_.cancels(), 1);
  service_.Complete(Found(1), 0);
  dispatcher_.Drain();
  EXPECT_EQ(view_.rows(), nullptr);
  EXPECT_EQ(controller_.state().search, SearchState::kSearching);
  service_.Complete(Found(2), 1);
  dispatcher_.Drain();
  ASSERT_NE(view_.rows(), nullptr);
  EXPECT_EQ(view_.rows()->size(), 2U);
}

TEST_F(ModulesControllerTest, CancelAndFailureEndTheSearch) {
  controller_.Start();
  controller_.Search();
  controller_.Cancel();
  EXPECT_EQ(service_.cancels(), 1);
  service_.Complete(std::unexpected(Error::Win32(services::kErrorCancelled, L"canceled")));
  dispatcher_.Drain();
  EXPECT_EQ(controller_.state().search, SearchState::kCanceled);
  EXPECT_TRUE(controller_.state().failure.empty());
  controller_.Search();
  service_.Complete(std::unexpected(Error::Win32(kErrorAccessDenied, L"mock")));
  dispatcher_.Drain();
  EXPECT_EQ(controller_.state().search, SearchState::kFailed);
  EXPECT_EQ(controller_.state().failure, Error::Win32(kErrorAccessDenied, L"mock").ToString());
}

TEST_F(ModulesControllerTest, ARefusedPatternDisablesSearch) {
  controller_.Start();
  controller_.SetPattern(L"a(");
  EXPECT_FALSE(controller_.state().pattern_error.has_value());
  controller_.SetRegex(true);
  EXPECT_TRUE(controller_.state().pattern_error.has_value());
  EXPECT_FALSE(controller_.state().enablement.enabled(ModuleCommand::kSearch));
  controller_.Search();
  EXPECT_TRUE(service_.queries().empty());
  controller_.SetRegex(false);
  EXPECT_TRUE(controller_.state().enablement.enabled(ModuleCommand::kSearch));
}

TEST_F(ModulesControllerTest, StopDisablesEveryCommandAndDropsTheResult) {
  controller_.Start();
  controller_.Search();
  controller_.Stop();
  EXPECT_EQ(controller_.state().search, SearchState::kCanceled);
  for (std::size_t i = 0; i < kModuleCommandCount; ++i) {
    EXPECT_FALSE(controller_.state().enablement.enabled(static_cast<ModuleCommand>(i)));
  }
  service_.Complete(Found(1));
  dispatcher_.Drain();
  EXPECT_EQ(view_.rows(), nullptr);
  controller_.Search();
  EXPECT_EQ(service_.queries().size(), 1U);
}

}  // namespace
}  // namespace qi::controllers
