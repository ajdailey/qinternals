// A HandleService and a HandlesView for the HandlesController tests. Each records the thread of
// every call (ThreadCheck, fakes.h).

#pragma once

#include <chrono>
#include <cstddef>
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

  void ShowRows(const std::shared_ptr<const std::vector<services::FoundHandle>>& rows,
                const std::vector<std::uint32_t>& order) override {
    check_->Check("ShowRows");
    if (rows != shown_) {
      ++replacements_;
      order_ = order;
    }
    shown_ = rows;
  }
  void ShowOrder(const std::vector<std::uint32_t>& order) override {
    check_->Check("ShowOrder");
    order_ = order;
    ++orders_alone_;
  }
  void ShowState(const HandlesState& state) override {
    check_->Check("ShowState");
    states_.push_back(state);
  }

  [[nodiscard]] std::vector<services::FoundHandle> rows() const {
    return shown_ ? *shown_ : std::vector<services::FoundHandle>();
  }
  [[nodiscard]] const std::vector<std::uint32_t>& order() const noexcept { return order_; }
  [[nodiscard]] const std::vector<HandlesState>& states() const noexcept { return states_; }
  // The ShowOrder calls.
  [[nodiscard]] int orders_alone() const noexcept { return orders_alone_; }
  [[nodiscard]] int replacements() const noexcept { return replacements_; }

 private:
  ThreadCheck* check_;
  std::shared_ptr<const std::vector<services::FoundHandle>> shown_;
  std::vector<std::uint32_t> order_;
  std::vector<HandlesState> states_;
  int replacements_ = 0;
  int orders_alone_ = 0;
};

// A HandleService the test drives: PostBatch, Complete, CompleteSort and Fire post through the
// ManualDispatcher as the real service does, the busy guard released before the completion. A
// pattern containing '(' is refused as a regular expression.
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
  services::Ticket Sort(std::shared_ptr<const std::vector<services::FoundHandle>> rows,
                        services::HandleOrder order, std::uint64_t generation,
                        services::BusyGuard busy,
                        services::Completion<std::vector<std::uint32_t>> done) override {
    check_->Check("Sort");
    sorts_.push_back(SortPending{.rows = std::move(rows),
                                 .order = order,
                                 .generation = generation,
                                 .busy = std::move(busy),
                                 .done = std::move(done)});
    return services::Ticket([this] { ++sort_cancels_; });
  }
  void Discard(std::shared_ptr<const std::vector<services::FoundHandle>> rows) override {
    check_->Check("Discard");
    discarded_ += rows ? 1 : 0;
  }
  services::Ticket RunEvery(std::chrono::milliseconds period, std::uint64_t generation,
                            services::Tick tick) override {
    check_->Check("RunEvery");
    const std::size_t index = timers_.size();
    timers_.push_back(Timer{.period = period,
                            .generation = generation,
                            .tick = std::make_shared<services::Tick>(std::move(tick)),
                            .running = true});
    return services::Ticket([this, index] { timers_.at(index).running = false; });
  }

  // Posts sort `index`'s result (the latest by default).
  void CompleteSort(Result<std::vector<std::uint32_t>> result,
                    std::optional<std::size_t> index = {}) {
    SortPending& pending = sorts_.at(index.value_or(sorts_.size() - 1));
    dispatcher_->Post(L"mock result",
                      [busy = std::move(pending.busy), done = std::move(pending.done),
                       generation = pending.generation, outcome = std::move(result)]() mutable {
                        busy.Release();
                        done(generation, std::move(outcome));
                      });
  }
  // Posts one tick of timer `index` (the latest by default).
  void Fire(std::optional<std::size_t> index = {}) {
    const Timer& timer = timers_.at(index.value_or(timers_.size() - 1));
    dispatcher_->Post(L"mock result",
                      [tick = timer.tick, generation = timer.generation] { (*tick)(generation); });
  }

  // Posts `batch` to search `index` (the latest by default).
  void PostBatch(services::HandleBatch batch, std::optional<std::size_t> index = {}) {
    const Pending& pending = searches_.at(index.value_or(searches_.size() - 1));
    dispatcher_->Post(L"mock result",
                      [batches = pending.batches, generation = pending.generation,
                       posted = std::move(batch)] { (*batches)(generation, posted); });
  }
  // Posts search `index`'s result (the latest by default).
  void Complete(Result<services::HandleSearchResult> result,
                std::optional<std::size_t> index = {}) {
    Pending& pending = searches_.at(index.value_or(searches_.size() - 1));
    dispatcher_->Post(L"mock result",
                      [busy = std::move(pending.busy), done = std::move(pending.done),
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
  [[nodiscard]] int discarded() const noexcept { return discarded_; }
  [[nodiscard]] int sort_cancels() const noexcept { return sort_cancels_; }
  [[nodiscard]] std::size_t sorts() const noexcept { return sorts_.size(); }
  [[nodiscard]] const services::HandleOrder& sort_order(std::size_t index) const {
    return sorts_.at(index).order;
  }
  [[nodiscard]] bool sort_busy(std::size_t index) const {
    return sorts_.at(index).busy.raises_busy();
  }
  [[nodiscard]] std::size_t timers() const noexcept { return timers_.size(); }
  [[nodiscard]] bool running(std::size_t index) const { return timers_.at(index).running; }
  [[nodiscard]] std::chrono::milliseconds period(std::size_t index) const {
    return timers_.at(index).period;
  }

 private:
  struct SortPending {
    std::shared_ptr<const std::vector<services::FoundHandle>> rows;
    services::HandleOrder order;
    std::uint64_t generation = 0;
    services::BusyGuard busy;
    services::Completion<std::vector<std::uint32_t>> done;
  };
  struct Timer {
    std::chrono::milliseconds period{0};
    std::uint64_t generation = 0;
    std::shared_ptr<services::Tick> tick;
    bool running = false;
  };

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
  std::vector<SortPending> sorts_;
  std::vector<Timer> timers_;
  int cancels_ = 0;
  int sort_cancels_ = 0;
  int discarded_ = 0;
};

}  // namespace qi::controllers
