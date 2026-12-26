#pragma once

// The counters services' fake, shared by the NetworkController and ProcessesController tests: each
// subscriber's Count and Stop recorded, its updates posted by the test.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "fakes.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/services/network_counters.h"
#include "qi/services/operation.h"
#include "qi/snapshot/process_activity.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {

template <typename Table>
class FakeCounters final : public services::CountersService<Table> {
 public:
  using Update = services::CounterUpdateOf<Table>;
  using Subscriber = services::CounterSubscriber;

  FakeCounters(ThreadCheck& check, test_support::ManualDispatcher& dispatcher)
      : check_(&check), dispatcher_(&dispatcher) {}

  void Count(Subscriber subscriber, std::chrono::milliseconds interval, std::uint64_t generation,
             services::Updates<Update> updates) override {
    check_->Check("Count");
    Record& record = RecordOf(subscriber);
    record.intervals.push_back(interval);
    record.generation = generation;
    record.updates = std::make_shared<services::Updates<Update>>(std::move(updates));
    record.counting = true;
  }
  void Stop(Subscriber subscriber) override {
    check_->Check("Stop");
    Record& record = RecordOf(subscriber);
    record.counting = false;
    ++record.stops;
  }

  // Posts `update` to `subscriber`'s last Count, with its generation, as the coalesced watch does.
  void DeliverCounters(Update update, Subscriber subscriber = Subscriber::kNetworkList) {
    const Record& record = RecordOf(subscriber);
    dispatcher_->Post(L"mock counters",
                      [updates = record.updates, generation = record.generation,
                       delivered = std::move(update)] { (*updates)(generation, delivered); });
  }

  [[nodiscard]] bool counting(Subscriber subscriber = Subscriber::kNetworkList) const {
    return RecordOf(subscriber).counting;
  }
  [[nodiscard]] int count_stops(Subscriber subscriber = Subscriber::kNetworkList) const {
    return RecordOf(subscriber).stops;
  }
  [[nodiscard]] const std::vector<std::chrono::milliseconds>& count_intervals(
      Subscriber subscriber = Subscriber::kNetworkList) const {
    return RecordOf(subscriber).intervals;
  }

 private:
  struct Record {
    std::shared_ptr<services::Updates<Update>> updates;
    std::uint64_t generation = 0;
    bool counting = false;
    int stops = 0;
    std::vector<std::chrono::milliseconds> intervals;
  };

  [[nodiscard]] Record& RecordOf(Subscriber subscriber) {
    return records_.at(static_cast<std::size_t>(subscriber));
  }
  [[nodiscard]] const Record& RecordOf(Subscriber subscriber) const {
    return records_.at(static_cast<std::size_t>(subscriber));
  }

  ThreadCheck* check_;
  test_support::ManualDispatcher* dispatcher_;
  std::array<Record, services::kCounterSubscriberCount> records_{};
};

using FakeCountersService = FakeCounters<services::NetworkCounterTable>;
using FakeDiskCountersService = FakeCounters<snapshot::ProcessDisk>;

}  // namespace qi::controllers
