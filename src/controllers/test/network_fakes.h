#pragma once

// The network list's fake service and view, shared by the NetworkController tests.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <utility>
#include <vector>

#include "fakes.h"
#include "qi/common/expected.h"
#include "qi/controllers/network_controller.h"
#include "qi/services/busy.h"
#include "qi/services/network_choices.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/network_columns.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {

using Snapshot = std::shared_ptr<const snapshot::EndpointSnapshot>;
using Rows = std::shared_ptr<const services::NetworkRows>;
using Names = std::shared_ptr<const services::AddressNameMap>;
using Counters = std::shared_ptr<const services::NetworkCounterTable>;

class FakeNetworkService final : public services::NetworkService {
 public:
  FakeNetworkService(ThreadCheck& check, test_support::ManualDispatcher& dispatcher)
      : check_(&check), dispatcher_(&dispatcher) {}

  services::Ticket Take(std::uint64_t generation, services::BusyGuard busy,
                        services::Completion<Snapshot> done) override {
    check_->Check("Take");
    take_.Take(generation, std::move(busy), std::move(done));
    return take_.Ticket();
  }
  void Watch(std::chrono::milliseconds interval, std::uint64_t generation,
             services::Updates<Snapshot> updates) override {
    check_->Check("Watch");
    intervals_.push_back(interval);
    watch_generation_ = generation;
    updates_ = std::make_shared<services::Updates<Snapshot>>(std::move(updates));
    watching_ = true;
  }
  void StopWatching() override {
    check_->Check("StopWatching");
    watching_ = false;
    ++stops_;
  }
  services::Ticket Arrange(services::NetworkArrangeRequest request, std::uint64_t generation,
                           services::BusyGuard busy, services::Completion<Rows> done) override {
    check_->Check("Arrange");
    requests_.push_back(request);
    busy_.push_back(busy.raises_busy());
    arrangements_.push_back(std::make_unique<Pending<Rows>>());
    arrangements_.back()->Take(generation, std::move(busy), std::move(done));
    return arrangements_.back()->Ticket();
  }
  void Count(std::chrono::milliseconds interval, std::uint64_t generation,
             services::Updates<services::CounterUpdate> updates) override {
    check_->Check("Count");
    count_intervals_.push_back(interval);
    count_generation_ = generation;
    counter_updates_ =
        std::make_shared<services::Updates<services::CounterUpdate>>(std::move(updates));
    counting_ = true;
  }
  void StopCounting() override {
    check_->Check("StopCounting");
    counting_ = false;
    ++count_stops_;
  }
  services::Ticket Resolve(std::vector<snapshot::IpAddress> addresses, std::uint64_t generation,
                           services::Completion<Names> done) override {
    check_->Check("Resolve");
    asked_.push_back(std::move(addresses));
    lookups_.push_back(std::make_unique<Pending<Names>>());
    lookups_.back()->Take(generation, services::BusyGuard(), std::move(done));
    return lookups_.back()->Ticket();
  }

  // Posts a watch delivery with the generation of the last Watch, as the coalesced watch does.
  void Deliver(Snapshot snapshot) {
    dispatcher_->Post(L"mock watch",
                      [updates = updates_, generation = watch_generation_,
                       taken = std::move(snapshot)] { (*updates)(generation, taken); });
  }
  // Posts a counters update with the generation of the last Count, as the coalesced watch does.
  void DeliverCounters(services::CounterUpdate update) {
    dispatcher_->Post(L"mock counters",
                      [updates = counter_updates_, generation = count_generation_,
                       delivered = std::move(update)] { (*updates)(generation, delivered); });
  }
  // Posts arrangement `index`'s rows: its snapshot's rows, unmarked; none without a snapshot.
  void CompleteArrange(std::size_t index) {
    const services::NetworkArrangeRequest& request = requests_.at(index);
    auto rows = std::make_shared<services::NetworkRows>();
    rows->snapshot = request.snapshot;
    rows->previous = request.previous;
    if (request.snapshot) {
      for (const snapshot::EndpointRow& row : request.snapshot->rows) {
        rows->rows.push_back({.row = row, .mark = services::EndpointMark::kNone});
      }
    }
    rows->endpoints = rows->rows.size();
    static_cast<void>(arrangements_.at(index)->Complete(*dispatcher_, Rows(std::move(rows))));
  }
  void FailArrange(std::size_t index, const Error& error) {
    static_cast<void>(arrangements_.at(index)->Complete(*dispatcher_, std::unexpected(error)));
  }
  void CompleteTake(Result<Snapshot> result) {
    static_cast<void>(take_.Complete(*dispatcher_, std::move(result)));
  }
  void CompleteResolve(std::size_t index, services::AddressNameMap names) {
    static_cast<void>(lookups_.at(index)->Complete(
        *dispatcher_, Names(std::make_shared<const services::AddressNameMap>(std::move(names)))));
  }

  [[nodiscard]] const std::vector<services::NetworkArrangeRequest>& requests() const noexcept {
    return requests_;
  }
  [[nodiscard]] bool busy(std::size_t index) const { return busy_.at(index); }
  [[nodiscard]] int arrange_cancels(std::size_t index) const {
    return arrangements_.at(index)->cancels();
  }
  [[nodiscard]] const std::vector<std::vector<snapshot::IpAddress>>& asked() const noexcept {
    return asked_;
  }
  [[nodiscard]] int lookup_cancels(std::size_t index) const {
    return lookups_.at(index)->cancels();
  }
  [[nodiscard]] const Pending<Snapshot>& take() const noexcept { return take_; }
  [[nodiscard]] bool watching() const noexcept { return watching_; }
  [[nodiscard]] int stops() const noexcept { return stops_; }
  [[nodiscard]] const std::vector<std::chrono::milliseconds>& intervals() const noexcept {
    return intervals_;
  }
  [[nodiscard]] bool counting() const noexcept { return counting_; }
  [[nodiscard]] int count_stops() const noexcept { return count_stops_; }
  [[nodiscard]] const std::vector<std::chrono::milliseconds>& count_intervals() const noexcept {
    return count_intervals_;
  }

 private:
  ThreadCheck* check_;
  test_support::ManualDispatcher* dispatcher_;
  Pending<Snapshot> take_;
  std::shared_ptr<services::Updates<Snapshot>> updates_;
  std::uint64_t watch_generation_ = 0;
  bool watching_ = false;
  int stops_ = 0;
  std::vector<std::chrono::milliseconds> intervals_;
  std::vector<services::NetworkArrangeRequest> requests_;
  std::vector<bool> busy_;
  std::vector<std::unique_ptr<Pending<Rows>>> arrangements_;
  std::vector<std::vector<snapshot::IpAddress>> asked_;
  std::vector<std::unique_ptr<Pending<Names>>> lookups_;
  std::shared_ptr<services::Updates<services::CounterUpdate>> counter_updates_;
  std::uint64_t count_generation_ = 0;
  bool counting_ = false;
  int count_stops_ = 0;
  std::vector<std::chrono::milliseconds> count_intervals_;
};

// Records each save; the next save throws std::bad_alloc after FailNextSave.
class FakeNetworkChoices final : public services::NetworkChoices {
 public:
  explicit FakeNetworkChoices(ThreadCheck& check) : check_(&check) {}

  void SaveResolve(bool resolve) override {
    check_->Check("SaveResolve");
    Fail();
    resolves_.push_back(resolve);
  }
  void SaveNetworkColumns(const snapshot::NetworkLayout& columns,
                          const std::optional<services::NetworkOrder>& order) override {
    check_->Check("SaveNetworkColumns");
    Fail();
    columns_.push_back(columns);
    orders_.push_back(order);
  }
  void FailNextSave() noexcept { fail_next_ = true; }

  [[nodiscard]] const std::vector<bool>& resolves() const noexcept { return resolves_; }
  [[nodiscard]] const std::vector<snapshot::NetworkLayout>& columns() const noexcept {
    return columns_;
  }
  [[nodiscard]] const std::vector<std::optional<services::NetworkOrder>>& orders() const noexcept {
    return orders_;
  }

 private:
  void Fail() {
    if (std::exchange(fail_next_, false)) {
      throw std::bad_alloc();
    }
  }

  ThreadCheck* check_;
  bool fail_next_ = false;
  std::vector<bool> resolves_;
  std::vector<snapshot::NetworkLayout> columns_;
  std::vector<std::optional<services::NetworkOrder>> orders_;
};

class FakeNetworkView final : public NetworkView {
 public:
  explicit FakeNetworkView(ThreadCheck& check) : check_(&check) {}

  void ShowRows(const Rows& rows) override {
    check_->Check("ShowRows");
    rows_.push_back(rows);
  }
  void ShowNames(const Names& names) override {
    check_->Check("ShowNames");
    names_ = names;
  }
  void ShowCounters(const Counters& counters) override {
    check_->Check("ShowCounters");
    counters_.push_back(counters);
  }
  void ShowState(const NetworkState& state) override {
    check_->Check("ShowState");
    states_.push_back(state);
  }

  [[nodiscard]] const std::vector<Rows>& rows() const noexcept { return rows_; }
  [[nodiscard]] const Names& names() const noexcept { return names_; }
  [[nodiscard]] const std::vector<Counters>& counters() const noexcept { return counters_; }
  [[nodiscard]] const NetworkState& state() const { return states_.back(); }

 private:
  ThreadCheck* check_;
  std::vector<Rows> rows_;
  Names names_;
  std::vector<Counters> counters_;
  std::vector<NetworkState> states_;
};

}  // namespace qi::controllers
