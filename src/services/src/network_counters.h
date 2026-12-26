#pragma once

#include <cstdint>
#include <memory>
#include <mutex>

#include "event_rates.h"
#include "keyed_counters.h"
#include "qi/etw/kernel_network.h"
#include "qi/native/performance_clock.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/process_activity.h"

namespace qi::services::detail {

// The key an event counts under (CounterKey).
[[nodiscard]] CounterKey CounterKeyOfEvent(const etw::NetworkEvent& event);
// Whether `event` adds to its process's traffic (snapshot::ProcessTraffic): every data event but
// loopback, a remote address in 127.0.0.0/8, ::1 or IPv4-mapped 127.0.0.0/8. Traffic to this
// computer's own non-loopback address counts.
[[nodiscard]] bool CountsAsProcessTraffic(const etw::NetworkEvent& event);

// Sums the events of one session per CounterKey, and per PID those CountsAsProcessTraffic takes.
// Add runs on the consumer thread and Publish on a worker; each takes the lock for its own work
// only.
class NetworkCounters {
 public:
  // `clock`: the one of the events' time stamps.
  explicit NetworkCounters(const native::PerformanceClock& clock);

  // The session runs from `now`, a counter value: the rates start here.
  void StartRates(std::int64_t now);

  // `timestamp`: the event's (native::EtwEvent::timestamp).
  void Add(const etw::NetworkEvent& event, std::int64_t timestamp);
  // The counts of every event so far, by key and by PID, with the rates of the RateInterval that
  // ends kLateEventWait before `now`.
  [[nodiscard]] std::shared_ptr<const NetworkCounterTable> Publish(
      const native::PerformanceClock& now);

 private:
  std::mutex mutex_;  // Guards the members below; held for no call.
  RateInterval interval_;
  KeyedCounters<CounterKey, EndpointCounts> endpoints_;
  KeyedCounters<std::uint32_t, snapshot::TrafficCounts> processes_;
};

}  // namespace qi::services::detail
