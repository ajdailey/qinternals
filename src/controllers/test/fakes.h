// Fakes for controller tests. Each records the thread of every call: a call off the thread that
// made the fake (the test thread, which drains the ManualDispatcher) is a violation, and the
// fixture's TearDown fails the test on any.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/controllers/processes_controller.h"
#include "qi/history/published.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/services/process_service.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {

// Records calls made off its owner thread: by default the thread that constructed it.
class ThreadCheck {
 public:
  ThreadCheck() = default;
  explicit ThreadCheck(std::thread::id owner) : owner_(owner) {}

  void Check(const char* call) {
    if (std::this_thread::get_id() != owner_) {
      const std::scoped_lock lock(mutex_);
      violations_.emplace_back(call);
    }
  }
  [[nodiscard]] std::vector<std::string> TakeViolations() {
    const std::scoped_lock lock(mutex_);
    return std::exchange(violations_, {});
  }

 private:
  std::thread::id owner_ = std::this_thread::get_id();
  std::mutex mutex_;
  std::vector<std::string> violations_;
};

class FakeProcessesView final : public ProcessesView {
 public:
  explicit FakeProcessesView(ThreadCheck& check) : check_(&check) {}

  void ShowRows(const std::shared_ptr<const snapshot::ArrangedRows>& rows) override {
    check_->Check("ShowRows");
    shown_.push_back(rows);
  }
  void ShowState(const ProcessesState& state) override {
    check_->Check("ShowState");
    states_.push_back(state);
  }

  [[nodiscard]] const std::vector<std::shared_ptr<const snapshot::ArrangedRows>>& shown()
      const noexcept {
    return shown_;
  }
  [[nodiscard]] const std::vector<ProcessesState>& states() const noexcept { return states_; }
  [[nodiscard]] std::size_t calls() const noexcept { return shown_.size() + states_.size(); }

 private:
  ThreadCheck* check_;
  std::vector<std::shared_ptr<const snapshot::ArrangedRows>> shown_;
  std::vector<ProcessesState> states_;
};

// A ProcessService the test drives: Publish, CompleteRefresh and CompleteArrange post through the
// ManualDispatcher as the real service does, the busy guard released before the completion.
class FakeProcessService final : public services::ProcessService {
 public:
  FakeProcessService(ThreadCheck& check, test_support::ManualDispatcher& dispatcher)
      : check_(&check), dispatcher_(&dispatcher) {}

  void Watch(std::uint64_t generation, services::Updates<history::Latest> updates) override {
    check_->Check("Watch");
    watch_generation_ = generation;
    updates_ = std::make_shared<services::Updates<history::Latest>>(std::move(updates));
  }
  void StopWatching() override {
    check_->Check("StopWatching");
    ++stops_;
    updates_.reset();
  }
  void SetInterval(std::chrono::milliseconds interval) override {
    check_->Check("SetInterval");
    intervals_.push_back(interval);
  }
  void SetColumns(snapshot::ColumnSet columns) override {
    check_->Check("SetColumns");
    columns_.push_back(columns);
  }
  services::Ticket RefreshNow(std::uint64_t generation, services::BusyGuard busy,
                              services::Completion<history::Latest> done) override {
    check_->Check("RefreshNow");
    ++refreshes_;
    refresh_ = Pending{.generation = generation, .busy = std::move(busy), .done = std::move(done)};
    return services::Ticket([this] { ++cancels_; });
  }
  services::Ticket Arrange(
      snapshot::ArrangeRequest request, std::uint64_t generation, services::BusyGuard busy,
      services::Completion<std::shared_ptr<const snapshot::ArrangedRows>> done) override {
    check_->Check("Arrange");
    requests_.push_back(std::move(request));
    arrangements_.push_back(
        {.generation = generation, .busy = std::move(busy), .done = std::move(done)});
    if (std::exchange(throw_after_arrange_, false)) {
      static_cast<void>(CompleteArrange());
      throw std::bad_alloc();
    }
    return services::Ticket([this] { ++arrange_cancels_; });
  }
  services::Ticket ReadSystemHistory(
      std::uint64_t /*generation*/,
      services::Completion<std::shared_ptr<const history::SystemSlice>> /*done*/) override {
    check_->Check("ReadSystemHistory");
    return {};
  }
  services::Ticket ReadProcessHistory(
      const ProcessKey& /*key*/, std::uint64_t /*generation*/,
      services::Completion<std::shared_ptr<const history::ProcessSlice>> /*done*/) override {
    check_->Check("ReadProcessHistory");
    return {};
  }

  // Posts `latest` to the watch with `generation` (the watch's own by default).
  void Publish(const history::Latest& latest, std::optional<std::uint64_t> generation = {}) {
    if (!updates_) {
      return;
    }
    dispatcher_->Post(L"mock result", [updates = updates_, latest,
                                       posted = generation.value_or(watch_generation_)] {
      (*updates)(posted, latest);
    });
  }
  // Posts the pending Refresh Now's result.
  void CompleteRefresh(Result<history::Latest> result) {
    std::optional<Pending> pending = std::exchange(refresh_, std::nullopt);
    if (!pending) {
      return;
    }
    dispatcher_->Post(L"mock result",
                      [taken = std::move(*pending), outcome = std::move(result)]() mutable {
                        taken.busy.Release();
                        taken.done(taken.generation, std::move(outcome));
                      });
  }
  // Posts the oldest pending arrangement's result: its request's rows arranged (the index order),
  // or `error`. False when none is pending.
  bool CompleteArrange(std::optional<Error> error = {}) {
    if (arrangements_.empty()) {
      return false;
    }
    PendingArrange pending = std::move(arrangements_.front());
    arrangements_.erase(arrangements_.begin());
    auto rows = std::make_shared<snapshot::ArrangedRows>();
    const snapshot::ArrangeRequest& request =
        requests_.at(requests_.size() - arrangements_.size() - 1);
    rows->processes = request.processes;
    rows->previous = request.previous;
    rows->traffic = request.traffic;
    rows->disk = request.disk;
    Result<std::shared_ptr<const snapshot::ArrangedRows>> result = std::move(rows);
    if (error) {
      result = std::unexpected(*error);
    }
    dispatcher_->Post(L"mock result",
                      [taken = std::move(pending), outcome = std::move(result)]() mutable {
                        taken.busy.Release();
                        taken.done(taken.generation, std::move(outcome));
                      });
    return true;
  }
  // The next Arrange posts its completion, then throws: a submission that failed after its task
  // was queued.
  void ThrowAfterNextArrange() noexcept { throw_after_arrange_ = true; }
  // Every request so far, and the arrangements not completed.
  [[nodiscard]] const std::vector<snapshot::ArrangeRequest>& requests() const noexcept {
    return requests_;
  }
  [[nodiscard]] std::size_t arranging() const noexcept { return arrangements_.size(); }
  [[nodiscard]] bool arranging_busy() const noexcept {
    return !arrangements_.empty() && arrangements_.back().busy.raises_busy();
  }
  [[nodiscard]] int arrange_cancels() const noexcept { return arrange_cancels_; }
  [[nodiscard]] bool refresh_pending() const noexcept { return refresh_.has_value(); }
  [[nodiscard]] std::uint64_t watch_generation() const noexcept { return watch_generation_; }
  // Every SetInterval and SetColumns.
  [[nodiscard]] const std::vector<std::chrono::milliseconds>& intervals() const noexcept {
    return intervals_;
  }
  [[nodiscard]] const std::vector<snapshot::ColumnSet>& columns() const noexcept {
    return columns_;
  }
  [[nodiscard]] int refreshes() const noexcept { return refreshes_; }
  [[nodiscard]] int stops() const noexcept { return stops_; }
  [[nodiscard]] int cancels() const noexcept { return cancels_; }

 private:
  struct Pending {
    std::uint64_t generation = 0;
    services::BusyGuard busy;
    services::Completion<history::Latest> done;
  };

  struct PendingArrange {
    std::uint64_t generation = 0;
    services::BusyGuard busy;
    services::Completion<std::shared_ptr<const snapshot::ArrangedRows>> done;
  };

  ThreadCheck* check_;
  test_support::ManualDispatcher* dispatcher_;
  std::vector<snapshot::ArrangeRequest> requests_;
  std::vector<PendingArrange> arrangements_;
  int arrange_cancels_ = 0;
  bool throw_after_arrange_ = false;
  std::shared_ptr<services::Updates<history::Latest>> updates_;
  std::optional<Pending> refresh_;
  std::uint64_t watch_generation_ = 0;
  std::vector<std::chrono::milliseconds> intervals_;
  std::vector<snapshot::ColumnSet> columns_;
  int refreshes_ = 0;
  int stops_ = 0;
  int cancels_ = 0;
};

}  // namespace qi::controllers
