#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string_view>

#include "coalesced_watch.h"
#include "counter_source.h"
#include "disk_counters.h"
#include "network_counters.h"
#include "qi/etw/kernel_disk.h"
#include "qi/etw/kernel_network.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/services/network_counters.h"
#include "qi/services/operation.h"
#include "qi/snapshot/process_activity.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/workers.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::services::detail {

// A kind of counters session: its events, what sums them (Add, StartRates and Publish), what that
// publishes, the name its log lines, its shutdown step and its Workers tasks carry, and the names
// of its Dispatcher tasks: the updates by CounterSubscriber, and the last Stop.
struct NetworkSessionKind {
  using Event = etw::NetworkEvent;
  using Counters = NetworkCounters;
  using Table = NetworkCounterTable;
  static constexpr std::wstring_view kName = L"network counters";
  static constexpr std::array<workers::TaskName, kCounterSubscriberCount> kUpdateTasks{
      L"network counters network list", L"network counters process list"};
  static constexpr workers::TaskName kLastStopTask = L"network counters last stop";
};
struct DiskSessionKind {
  using Event = etw::DiskEvent;
  using Counters = DiskCounters;
  using Table = snapshot::ProcessDisk;
  static constexpr std::wstring_view kName = L"disk counters";
  static constexpr std::array<workers::TaskName, kCounterSubscriberCount> kUpdateTasks{
      L"disk counters network list", L"disk counters process list"};
  static constexpr workers::TaskName kLastStopTask = L"disk counters last stop";
};

// CountersService of one kind of session over a CounterSource. Count and Stop run on the controller
// thread and touch no lock a worker holds across a call: the start, the update and the stop run on
// the I/O pool, one attempt at a time under the attempt's etw::SessionLock. Shutdown step 4 and the
// destructor take that lock within 1 s to stop a session left running, or stop the session by its
// name.
//
// The session runs while one subscriber counts. Each subscriber has its own CoalescedWatch, and
// with it its generation; one timer at the latest Count's interval publishes the counts once and
// offers them to every subscriber. The last Stop posts the session's stop through the Dispatcher:
// a Count before that task runs keeps the session, so a switch between the two lists, which hides
// one before it shows the other, keeps the counts. After shutdown step 1 the Dispatcher drops the
// task and step 4 stops the session. A task delivers nothing to a subscriber once a Stop of that
// subscriber has come after the Count that submitted it.
template <typename Kind>
class Counting final : public CountersService<typename Kind::Table> {
 public:
  using Event = typename Kind::Event;
  using Update = CounterUpdateOf<typename Kind::Table>;

  Counting(workers::Workers& workers, workers::Dispatcher& dispatcher, LogSink& log,
           std::unique_ptr<CounterSource<Event>> source);
  Counting(const Counting&) = delete;
  Counting& operator=(const Counting&) = delete;
  Counting(Counting&&) = delete;
  Counting& operator=(Counting&&) = delete;
  ~Counting() override;

  void Count(CounterSubscriber subscriber, std::chrono::milliseconds interval,
             std::uint64_t generation, Updates<Update> updates) override;
  void Stop(CounterSubscriber subscriber) override;

 private:
  struct State;    // The worker side, under the attempt's lock.
  struct Session;  // The controller thread's side, which the posted stop reaches.
  using Watch = CoalescedWatch<Update>;
  using Watches = std::array<Watch, kCounterSubscriberCount>;

  // Each subscriber's watch epoch now, which a task offers against.
  [[nodiscard]] std::array<std::uint64_t, kCounterSubscriberCount> Epochs() const;

  workers::Dispatcher* dispatcher_;
  std::shared_ptr<State> state_;
  std::shared_ptr<Session> session_;
  Watches watches_;
  std::array<bool, kCounterSubscriberCount> counting_{};  // Between a Count and a Stop.
  workers::TimerHandle timer_;
};

extern template class Counting<NetworkSessionKind>;
extern template class Counting<DiskSessionKind>;

using NetworkCounting = Counting<NetworkSessionKind>;
using DiskCounting = Counting<DiskSessionKind>;

}  // namespace qi::services::detail
