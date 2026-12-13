// A HandleService and a HandlesView for the HandlesController tests. Each records the thread of
// every call (ThreadCheck, fakes.h).

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "fakes.h"
#include "qi/common/expected.h"
#include "qi/controllers/handles_controller.h"
#include "qi/query/regex_error.h"
#include "qi/services/busy.h"
#include "qi/services/handle_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {

class FakeHandlesView final : public HandlesView {
 public:
  explicit FakeHandlesView(ThreadCheck& check) : check_(&check) {}

  void ClearRows() override {
    check_->Check("ClearRows");
    rows_.clear();
    ++clears_;
  }
  void AppendRows(const std::vector<services::FoundHandle>& rows) override {
    check_->Check("AppendRows");
    rows_.insert(rows_.end(), rows.begin(), rows.end());
  }
  void ShowState(const HandlesState& state) override {
    check_->Check("ShowState");
    states_.push_back(state);
  }

  [[nodiscard]] const std::vector<services::FoundHandle>& rows() const noexcept { return rows_; }
  [[nodiscard]] const std::vector<HandlesState>& states() const noexcept { return states_; }
  [[nodiscard]] int clears() const noexcept { return clears_; }

 private:
  ThreadCheck* check_;
  std::vector<services::FoundHandle> rows_;
  std::vector<HandlesState> states_;
  int clears_ = 0;
};

// A HandleService the test drives: PostBatch and Complete post through the ManualDispatcher as
// the real service does, the busy guard released before the completion. A pattern containing '('
// is refused as a regular expression.
class FakeHandleService final : public services::HandleService {
 public:
  FakeHandleService(ThreadCheck& check, test_support::ManualDispatcher& dispatcher)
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
  services::Ticket Search(services::HandleQuery query, std::uint64_t generation,
                          services::BusyGuard busy,
                          services::Updates<services::HandleBatch> batches,
                          services::Completion<services::HandleSearchResult> done) override {
    check_->Check("Search");
    queries_.push_back(std::move(query));
    searches_.push_back(Pending{
        .generation = generation,
        .busy = std::move(busy),
        .batches = std::make_shared<services::Updates<services::HandleBatch>>(std::move(batches)),
        .done = std::move(done)});
    return services::Ticket([this] { ++cancels_; });
  }

  // Posts `batch` to search `index` (the latest by default).
  void PostBatch(services::HandleBatch batch, std::optional<std::size_t> index = {}) {
    const Pending& pending = searches_.at(index.value_or(searches_.size() - 1));
    dispatcher_->Post([batches = pending.batches, generation = pending.generation,
                       posted = std::move(batch)] { (*batches)(generation, posted); });
  }
  // Posts search `index`'s result (the latest by default).
  void Complete(Result<services::HandleSearchResult> result,
                std::optional<std::size_t> index = {}) {
    Pending& pending = searches_.at(index.value_or(searches_.size() - 1));
    dispatcher_->Post([busy = std::move(pending.busy), done = std::move(pending.done),
                       generation = pending.generation, outcome = std::move(result)]() mutable {
      busy.Release();
      done(generation, std::move(outcome));
    });
  }

  [[nodiscard]] const std::vector<services::HandleQuery>& queries() const noexcept {
    return queries_;
  }
  [[nodiscard]] bool busy(std::size_t index) const {
    return searches_.at(index).busy.raises_busy();
  }
  [[nodiscard]] int cancels() const noexcept { return cancels_; }

 private:
  struct Pending {
    std::uint64_t generation = 0;
    services::BusyGuard busy;
    std::shared_ptr<services::Updates<services::HandleBatch>> batches;
    services::Completion<services::HandleSearchResult> done;
  };

  ThreadCheck* check_;
  test_support::ManualDispatcher* dispatcher_;
  std::vector<services::HandleQuery> queries_;
  std::vector<Pending> searches_;
  int cancels_ = 0;
};

}  // namespace qi::controllers
