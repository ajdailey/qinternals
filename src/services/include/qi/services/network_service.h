#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qi/enrich/address_name.h"
#include "qi/services/busy.h"
#include "qi/services/network_counters.h"
#include "qi/services/operation.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/network_columns.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::native {
struct ProbeReport;
}  // namespace qi::native

namespace qi::workers {
class Dispatcher;
class Workers;
}  // namespace qi::workers

namespace qi::services {

// Which endpoints a network list shows.
struct NetworkFilter {
  // Matched without case against the process name, the local and remote address text and the
  // decimal ports; empty matches every row.
  std::wstring text{};
  std::optional<std::uint32_t> pid{};  // One process.
  std::wstring process{};              // A process name prefix, compared without case.
  bool tcp = true;
  bool udp = true;
  bool listening = true;  // TCP rows in the LISTEN state.

  friend bool operator==(const NetworkFilter&, const NetworkFilter&) = default;
};

enum class EndpointMark : std::uint8_t {
  kNone,
  kNew,      // Absent from the snapshot shown before.
  kChanged,  // Its TCP state differs from the snapshot shown before.
  kClosed,   // In the snapshot shown before only: kept, marked, for one snapshot.
};

struct ShownEndpoint {
  snapshot::EndpointRow row{};
  EndpointMark mark = EndpointMark::kNone;

  friend bool operator==(const ShownEndpoint&, const ShownEndpoint&) = default;
};

// A network list: one snapshot's rows that pass the filter, marked against the snapshot shown
// before it, with that snapshot's closed rows that pass it, in the request's order.
struct NetworkRows {
  std::shared_ptr<const snapshot::EndpointSnapshot> snapshot;
  std::shared_ptr<const snapshot::EndpointSnapshot> previous;  // Null: nothing is marked.
  std::vector<ShownEndpoint> rows{};
  std::size_t endpoints = 0;  // Rows of `snapshot` among them; closed rows are not counted.
  std::size_t added = 0;
  std::size_t changed = 0;
  std::size_t closed = 0;
};

// A network list's sort, from a header click.
struct NetworkOrder {
  snapshot::NetworkColumn column = snapshot::NetworkColumn::kProcess;
  bool descending = false;

  friend bool operator==(const NetworkOrder&, const NetworkOrder&) = default;
};

struct NetworkArrangeRequest {
  std::shared_ptr<const snapshot::EndpointSnapshot> snapshot;
  std::shared_ptr<const snapshot::EndpointSnapshot> previous;  // Null: nothing is marked.
  NetworkFilter filter{};
  std::optional<NetworkOrder> order{};  // None: key order.
  // The counts a sort by a counter column reads; null sorts every row as uncounted.
  std::shared_ptr<const NetworkCounterTable> counters{};
};

using AddressNameMap = std::map<snapshot::IpAddress, enrich::AddressName>;

// The endpoint snapshots and address names, for the controllers. Called on the controller thread;
// every result arrives there through the Dispatcher.
class NetworkService {
 public:
  NetworkService() = default;
  NetworkService(const NetworkService&) = delete;
  NetworkService& operator=(const NetworkService&) = delete;
  NetworkService(NetworkService&&) = delete;
  NetworkService& operator=(NetworkService&&) = delete;
  virtual ~NetworkService() = default;

  // Busy: one endpoint snapshot on the I/O pool (Refresh Now, qi network). `busy` must raise the
  // busy count. Fails with ERROR_CANCELLED after Cancel.
  [[nodiscard]] virtual Ticket Take(
      std::uint64_t generation, BusyGuard busy,
      Completion<std::shared_ptr<const snapshot::EndpointSnapshot>> done) = 0;
  // Continuous: an endpoint snapshot on the I/O pool now and every `interval`, each delivered
  // coalesced (one not yet delivered is replaced by a newer one), until StopWatching or a later
  // Watch, which replaces `updates`. Nothing reads the tables while no one watches, and no
  // snapshot read before a StopWatching reaches a later Watch.
  virtual void Watch(std::chrono::milliseconds interval, std::uint64_t generation,
                     Updates<std::shared_ptr<const snapshot::EndpointSnapshot>> updates) = 0;
  virtual void StopWatching() = 0;
  // ArrangeEndpoints on the CPU pool. Busy when `busy` raises the busy count (the user's filter or
  // switch), continuous when it does not or is empty (a new snapshot).
  [[nodiscard]] virtual Ticket Arrange(NetworkArrangeRequest request, std::uint64_t generation,
                                       BusyGuard busy,
                                       Completion<std::shared_ptr<const NetworkRows>> done) = 0;
  // Continuous: the names of `addresses` (enrich::AddressNames) on the I/O pool in background
  // mode, delivered once, when each has its answer or enrich::kNameWaitBound after the task starts
  // its lookups. Fails with ERROR_CANCELLED after Cancel; the lookups queued for it alone are
  // dropped.
  [[nodiscard]] virtual Ticket Resolve(std::vector<snapshot::IpAddress> addresses,
                                       std::uint64_t generation,
                                       Completion<std::shared_ptr<const AddressNameMap>> done) = 0;
  // Continuous: the counters session (Microsoft-Windows-Kernel-Network in a private real-time
  // session), started on the I/O pool, its state delivered once started and every `interval`,
  // coalesced, until StopCounting. A later Count replaces `updates` and the interval and keeps a
  // running session and its counts. Not elevated, no session is attempted (kAdministrator). A
  // session that does not start, or whose consumer ends, is kUnavailable with the error, logged
  // once at WARN; the next Count after a StopCounting tries again.
  virtual void Count(std::chrono::milliseconds interval, std::uint64_t generation,
                     Updates<CounterUpdate> updates) = 0;
  // Stops the session on the I/O pool; nothing more is delivered. Shutdown step 4 stops a session
  // still running.
  virtual void StopCounting() = 0;
};

// What the network service uses; each pointer outlives the service.
struct NetworkContext {
  workers::Workers* workers = nullptr;
  workers::Dispatcher* dispatcher = nullptr;
  LogSink* log = nullptr;
  // The process list choice appends its note to the report (snapshot::ChooseProcessList).
  native::ProbeReport* report = nullptr;
};

// The NetworkService over this system: the endpoint tables, the process list the probe report
// allows, an enrich::AddressNames of its own, and the counters session. The service stays until
// Workers' shutdown has joined its threads, since a queued task uses it, and goes before the
// Workers object.
[[nodiscard]] std::unique_ptr<NetworkService> MakeNetworkService(const NetworkContext& context);

}  // namespace qi::services
