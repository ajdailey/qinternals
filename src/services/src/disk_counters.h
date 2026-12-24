#pragma once

#include <cstdint>
#include <memory>
#include <mutex>

#include "event_rates.h"
#include "keyed_counters.h"
#include "qi/etw/kernel_disk.h"
#include "qi/native/performance_clock.h"
#include "qi/snapshot/process_activity.h"

namespace qi::services::detail {

// Sums the transfers of one session per PID. Add runs on the consumer thread and Publish on a
// worker; each takes the lock for its own work only.
class DiskCounters {
 public:
  // `clock`: the one of the events' time stamps.
  explicit DiskCounters(const native::PerformanceClock& clock);

  // The session runs from `now`, a counter value: the rates start here.
  void StartRates(std::int64_t now);
  // `timestamp`: the event's (native::EtwEvent::timestamp).
  void Add(const etw::DiskEvent& event, std::int64_t timestamp);
  // The bytes of every event so far, by PID, with the rates of the RateInterval that ends
  // kLateEventWait before `now`.
  [[nodiscard]] std::shared_ptr<const snapshot::ProcessDisk> Publish(
      const native::PerformanceClock& now);

 private:
  std::mutex mutex_;  // Guards the members below; held for no call.
  RateInterval interval_;
  KeyedCounters<std::uint32_t, snapshot::DiskCounts> processes_;
};

}  // namespace qi::services::detail
