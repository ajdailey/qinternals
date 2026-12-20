#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>

#include "qi/etw/kernel_network.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/process_traffic.h"

namespace qi::services::detail {

// Keys, and PIDs, kept at most; past it, Publish drops those counted least recently.
inline constexpr std::size_t kMaxCounterKeys = std::size_t{1} << 16U;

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
  explicit NetworkCounters(std::chrono::steady_clock::time_point started) : published_(started) {}

  void Add(const etw::NetworkEvent& event);
  // The counts so far, by key and by PID, each rate over the time since the previous Publish (since
  // `started` for the first).
  [[nodiscard]] std::shared_ptr<const NetworkCounterTable> Publish(
      std::chrono::steady_clock::time_point now);

 private:
  template <typename Counts>
  struct Entry {
    Counts counts;
    std::uint64_t sent_before = 0;  // bytes_sent at the previous Publish.
    std::uint64_t received_before = 0;
    std::uint64_t last_added = 0;  // The Add sequence of its latest event.
  };

  std::mutex mutex_;  // Guards the members below; held for no call.
  std::map<CounterKey, Entry<EndpointCounts>> entries_;
  std::map<std::uint32_t, Entry<snapshot::TrafficCounts>> processes_;
  std::uint64_t added_ = 0;
  std::chrono::steady_clock::time_point published_;
};

}  // namespace qi::services::detail
