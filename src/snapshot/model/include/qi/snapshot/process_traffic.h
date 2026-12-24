#pragma once

#include <cstdint>
#include <map>
#include <optional>

namespace qi::snapshot {

// One process's network traffic since the counters session started.
struct TrafficCounts {
  std::uint64_t bytes_sent = 0;
  std::uint64_t bytes_received = 0;
  std::uint64_t send_rate = 0;  // Bytes per second over the counters session's last rate interval.
  std::uint64_t receive_rate = 0;

  friend bool operator==(const TrafficCounts&, const TrafficCounts&) = default;
};

// The traffic of each process the counters session saw, by PID: the Processes tab's Network
// column. A PID reused within one interval mixes both processes' bytes for that interval.
// Immutable once published.
struct ProcessTraffic {
  std::map<std::uint32_t, TrafficCounts> by_pid{};

  // Send plus receive rate of `pid`; nullopt when the session counted nothing for it.
  [[nodiscard]] std::optional<std::uint64_t> RateOf(std::uint32_t pid) const {
    const auto found = by_pid.find(pid);
    if (found == by_pid.end()) {
      return std::nullopt;
    }
    return found->second.send_rate + found->second.receive_rate;
  }
};

}  // namespace qi::snapshot
