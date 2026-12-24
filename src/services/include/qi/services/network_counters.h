#pragma once

#include <chrono>
#include <compare>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>

#include "qi/common/error.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/process_traffic.h"

namespace qi::services {

// The counters session's state, as one list (CounterSubscriber) sees it.
enum class CounterStatus : std::uint8_t {
  kOff,            // The list does not count: hidden, or qi network, which never shows it.
  kStarting,       // Shown; no update of the session has arrived yet.
  kAdministrator,  // Not elevated: no session is attempted.
  kCounting,       // The session runs.
  kUnavailable,    // The session did not start, or its consumer ended: CounterUpdate::error.
};

// One endpoint's traffic since the session started.
struct EndpointCounts {
  std::uint64_t bytes_sent = 0;
  std::uint64_t bytes_received = 0;
  std::uint64_t packets_sent = 0;  // Send events with a nonzero size.
  std::uint64_t packets_received = 0;
  std::uint64_t send_rate = 0;  // Bytes per second (NetworkCounterTable).
  std::uint64_t receive_rate = 0;

  friend bool operator==(const EndpointCounts&, const EndpointCounts&) = default;
};

// What counts are kept under: a TCP connection by its addresses and ports with PID 0, as
// snapshot::KeyOf keys it, so its counts stay through TIME_WAIT; a UDP socket by its family, local
// port and PID, both addresses zero, so a socket bound to any address takes the traffic of every
// address. Addresses carry no zone, and an IPv4-mapped IPv6 address is its IPv4 address.
struct CounterKey {
  snapshot::Protocol protocol = snapshot::Protocol::kTcp;
  snapshot::IpAddress local_address{};
  std::uint16_t local_port = 0;
  snapshot::IpAddress remote_address{};
  std::uint16_t remote_port = 0;
  std::uint32_t pid = 0;

  friend auto operator<=>(const CounterKey&, const CounterKey&) = default;
};

// The key of `row`; nullopt for a TCP listener, which neither sends nor receives.
[[nodiscard]] std::optional<CounterKey> CounterKeyOf(const snapshot::EndpointRow& row);

// The counts of one update. Immutable once published. The totals hold every event received. The
// rates cover one update interval of event time that ended 2.5 s earlier, when its events, which
// arrive up to about 2 s late, are in; an event that arrives later still counts in the totals only.
struct NetworkCounterTable {
  std::map<CounterKey, EndpointCounts> counts{};
  bool rates_known = true;  // False until the session's first such interval has ended.
  // The same events summed by PID: the Processes tab's Network column. Never null.
  std::shared_ptr<const snapshot::ProcessTraffic> traffic =
      std::make_shared<const snapshot::ProcessTraffic>();

  // The counts of `row`; nullopt when nothing was counted under its key.
  [[nodiscard]] std::optional<EndpointCounts> Find(const snapshot::EndpointRow& row) const;
};

// One delivery of NetworkCountersService::Count.
struct CounterUpdate {
  CounterStatus status = CounterStatus::kOff;
  std::chrono::system_clock::time_point since{};  // The session's start, which counts run from.
  std::shared_ptr<const NetworkCounterTable> table{};  // Null unless kCounting.
  std::uint64_t events_lost = 0;                       // EventsLost plus RealTimeBuffersLost.
  std::optional<Error> error{};                        // Why the status is kUnavailable.
};

}  // namespace qi::services
