#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>

#include "qi/etw/kernel_network.h"
#include "qi/services/network_counters.h"

namespace qi::services::detail {

// Keys kept at most; past it, Publish drops the keys counted least recently.
inline constexpr std::size_t kMaxCounterKeys = std::size_t{1} << 16U;

// The key an event counts under (CounterKey).
[[nodiscard]] CounterKey CounterKeyOfEvent(const etw::NetworkEvent& event);

// Sums the events of one session per CounterKey. Add runs on the consumer thread and Publish on a
// worker; each takes the lock for its own work only.
class NetworkCounters {
 public:
  explicit NetworkCounters(std::chrono::steady_clock::time_point started) : published_(started) {}

  void Add(const etw::NetworkEvent& event);
  // The counts so far, each rate over the time since the previous Publish (since `started` for
  // the first).
  [[nodiscard]] std::shared_ptr<const NetworkCounterTable> Publish(
      std::chrono::steady_clock::time_point now);

 private:
  struct Entry {
    EndpointCounts counts;
    std::uint64_t sent_before = 0;  // bytes_sent at the previous Publish.
    std::uint64_t received_before = 0;
    std::uint64_t last_added = 0;  // The Add sequence of its latest event.
  };

  std::mutex mutex_;  // Guards the members below; held for no call.
  std::map<CounterKey, Entry> entries_;
  std::uint64_t added_ = 0;
  std::chrono::steady_clock::time_point published_;
};

}  // namespace qi::services::detail
