// A ModuleService the module controllers' tests drive. It records the thread of every call
// (ThreadCheck, fakes.h).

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
#include "qi/query/regex_error.h"
#include "qi/services/busy.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {

// Complete, CompleteSort and Fire post through the ManualDispatcher as the real service does, the
// busy guard released before the completion. A pattern containing '(' is refused as a regular
// expression.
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
  services::Ticket Search(services::ModuleQuery query, std::optional<services::ModuleOrder> order,
                          std::uint64_t generation, services::BusyGuard busy,
                          services::Updates<services::ModuleCheckProgress> progress,
                          services::Completion<services::ModuleSearchResult> done) override {
    check_->Check("Search");
    progress_.push_back(
        std::make_shared<services::Updates<services::ModuleCheckProgress>>(std::move(progress)));
    progress_generations_.push_back(generation);
    queries_.push_back(std::move(query));
    orders_.push_back(order);
    searches_.push_back(std::make_unique<Pending<services::ModuleSearchResult>>());
    searches_.back()->Take(generation, std::move(busy), std::move(done));
    return services::Ticket([this] { ++cancels_; });
  }
  services::Ticket Sort(std::shared_ptr<const std::vector<services::FoundModule>> rows,
                        services::ModuleOrder order, std::uint64_t generation,
                        services::BusyGuard busy,
                        services::Completion<std::vector<std::uint32_t>> done) override {
    check_->Check("Sort");
    sorted_.push_back(std::move(rows));
    sort_orders_.push_back(order);
    sorts_.push_back(std::make_unique<Pending<std::vector<std::uint32_t>>>());
    sorts_.back()->Take(generation, std::move(busy), std::move(done));
    return services::Ticket([this] { ++sort_cancels_; });
  }
  void Discard(std::shared_ptr<const std::vector<services::FoundModule>> rows) override {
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

  // Posts search `index`'s result (the latest by default).
  void Complete(Result<services::ModuleSearchResult> result,
                std::optional<std::size_t> index = {}) {
    if (result && result->rows) {
      result->by_base = services::IndexByBase(*result->rows);  // As RunModuleSearch.
    }
    static_cast<void>(searches_.at(index.value_or(searches_.size() - 1))
                          ->Complete(*dispatcher_, std::move(result)));
  }
  // Posts a count of search `index` (the latest by default).
  void Progress(const services::ModuleCheckProgress& count, std::optional<std::size_t> index = {}) {
    const std::size_t search = index.value_or(progress_.size() - 1);
    dispatcher_->Post(L"mock progress", [updates = progress_.at(search), count,
                                         generation = progress_generations_.at(search)] {
      if (*updates) {
        (*updates)(generation, count);
      }
    });
  }
  // Posts sort `index`'s result (the latest by default).
  void CompleteSort(Result<std::vector<std::uint32_t>> result,
                    std::optional<std::size_t> index = {}) {
    static_cast<void>(
        sorts_.at(index.value_or(sorts_.size() - 1))->Complete(*dispatcher_, std::move(result)));
  }
  // Posts one tick of timer `index` (the latest by default).
  void Fire(std::optional<std::size_t> index = {}) {
    const Timer& timer = timers_.at(index.value_or(timers_.size() - 1));
    dispatcher_->Post(L"mock tick",
                      [tick = timer.tick, generation = timer.generation] { (*tick)(generation); });
  }

  [[nodiscard]] const std::vector<services::ModuleQuery>& queries() const noexcept {
    return queries_;
  }
  // The order each search was asked to sort by.
  [[nodiscard]] const std::vector<std::optional<services::ModuleOrder>>& orders() const noexcept {
    return orders_;
  }
  [[nodiscard]] bool busy(std::size_t index) const { return searches_.at(index)->raises_busy(); }
  [[nodiscard]] int cancels() const noexcept { return cancels_; }
  [[nodiscard]] const std::vector<services::ModuleOrder>& sort_orders() const noexcept {
    return sort_orders_;
  }
  [[nodiscard]] int sort_cancels() const noexcept { return sort_cancels_; }
  [[nodiscard]] int discarded() const noexcept { return discarded_; }
  [[nodiscard]] std::size_t timers() const noexcept { return timers_.size(); }
  [[nodiscard]] bool running(std::size_t index) const { return timers_.at(index).running; }

 private:
  struct Timer {
    std::chrono::milliseconds period{0};
    std::uint64_t generation = 0;
    std::shared_ptr<services::Tick> tick;
    bool running = false;
  };

  ThreadCheck* check_;
  test_support::ManualDispatcher* dispatcher_;
  std::vector<services::ModuleQuery> queries_;
  std::vector<std::optional<services::ModuleOrder>> orders_;
  std::vector<std::unique_ptr<Pending<services::ModuleSearchResult>>> searches_;
  std::vector<std::shared_ptr<services::Updates<services::ModuleCheckProgress>>> progress_;
  std::vector<std::uint64_t> progress_generations_;
  std::vector<std::shared_ptr<const std::vector<services::FoundModule>>> sorted_;
  std::vector<services::ModuleOrder> sort_orders_;
  std::vector<std::unique_ptr<Pending<std::vector<std::uint32_t>>>> sorts_;
  std::vector<Timer> timers_;
  int cancels_ = 0;
  int sort_cancels_ = 0;
  int discarded_ = 0;
};

}  // namespace qi::controllers
