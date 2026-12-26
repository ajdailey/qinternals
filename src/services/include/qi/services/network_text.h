#pragma once

#include <cstdint>
#include <string>

#include "qi/services/network_counters.h"
#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshot.h"

namespace qi::services {

// The text of an endpoint that qi network and the Network tab both show, without words of their
// own: each presentation passes its words in.

// How addresses and ports show: an address with its name from `names` and a port as its name from
// `ports` where they hold one, only numbers with `numeric`. Null maps hold nothing.
struct NetworkNaming {
  const AddressNameMap* names = nullptr;
  const snapshot::PortNames* ports = nullptr;
  bool numeric = false;
};

// The process column's words for a row without a process name.
struct NetworkProcessWords {
  std::wstring no_process;  // PID 0.
  std::wstring exited;      // A socket whose process has exited.
};

// The process column: the name, or the words for PID 0 and for an exited owner.
[[nodiscard]] std::wstring NetworkProcessText(const snapshot::EndpointRow& row,
                                              const NetworkProcessWords& words);
// The host name of an address; empty without one. Whoever controls the address's reverse zone
// chooses it, so a caller shows it beside the address, never in its place.
[[nodiscard]] std::wstring NetworkNameText(const snapshot::IpAddress& address,
                                           const NetworkNaming& naming);
// address:port, the port as its service name where it has one, then the host name in parentheses
// where the address has one: 198.51.100.7:https (mock.test). IPv6 addresses in brackets.
[[nodiscard]] std::wstring NetworkEndpointText(const snapshot::IpAddress& address,
                                               std::uint16_t port, snapshot::Protocol protocol,
                                               const NetworkNaming& naming);
// The naming of a row's local end: only remote addresses are looked up, so its address shows
// without a name; its port keeps `naming`'s.
[[nodiscard]] NetworkNaming LocalNaming(const NetworkNaming& naming) noexcept;
// The socket's creation time as UTC, 2026-12-18T10:20:30Z; empty when unknown.
[[nodiscard]] std::wstring CreatedText(std::uint64_t created);
// The socket's creation time in the current time zone (LocalTimeText); empty when unknown or
// before 1970.
[[nodiscard]] std::wstring CreatedLocalText(std::uint64_t created);

// What a counter cell of a row shows.
enum class CounterCell : std::uint8_t {
  kBlank,          // A TCP listener, which counts nothing, or no session yet (kOff, kStarting).
  kAdministrator,  // Not elevated: the reason's word.
  kUnavailable,    // The session did not start: the reason's word.
  kCounts,         // The counts the table holds for the row; 0 where it holds none.
};
[[nodiscard]] CounterCell CounterCellOf(const snapshot::EndpointRow& row, CounterStatus status);
// What a counter cell of a list that counts every row shows, the Processes tab's Network column.
[[nodiscard]] CounterCell CounterCellOf(CounterStatus status);

}  // namespace qi::services
