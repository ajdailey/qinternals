#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/controllers/controller_base.h"
#include "qi/controllers/network_counter_tracker.h"
#include "qi/controllers/notice.h"
#include "qi/controllers/processes_controller.h"
#include "qi/services/busy.h"
#include "qi/services/network_choices.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_counters_service.h"
#include "qi/services/network_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/network_columns.h"

namespace qi::controllers {

// Every command of the network list, in its enablement table (network_controller.cpp).
enum class NetworkCommand : std::uint8_t {
  kRefreshNow,  // Refresh Now.
  kCancel,      // Stops a Refresh Now in flight.
  kFilter,      // The filter box and the TCP, UDP and Listening boxes.
  kResolve,     // Resolve Addresses.
  kColumns,     // View > Columns on the list.
  kSort,        // A header click.
  kColumnSets,  // View > Column Sets: never on, since the sets hold Processes layouts.
};
inline constexpr std::size_t kNetworkCommandCount = 7;

using NetworkEnablement = Enablement<NetworkCommand, kNetworkCommandCount>;

// Whose remote addresses are looked up.
enum class LookupScope : std::uint8_t {
  kOnScreen,  // The addresses ShowOnScreen passes: the rows on screen.
  kAllRows,   // Every row shown: qi network.
};

// The network list's model state, which the view renders.
struct NetworkState {
  services::NetworkFilter filter{};
  bool resolve = true;
  snapshot::NetworkLayout columns{};
  std::optional<services::NetworkOrder> order{};  // None: key order.
  UpdateMode updates = UpdateMode::kLive;
  bool visible = false;
  std::uint64_t snapshot = 0;  // The sequence of the snapshot shown; 0 before the first.
  std::size_t endpoints = 0;   // The rows' counts (services::NetworkRows).
  std::size_t added = 0;
  std::size_t changed = 0;
  std::size_t closed = 0;
  std::vector<snapshot::FamilyFailure> failures{};  // The shown snapshot's unread tables.
  std::wstring owners_failure{};  // Its process list failure: the rows have no owners.
  std::wstring failure{};         // The last Refresh Now or arrangement that failed.
  bool resolving = false;         // A lookup of the rows' addresses in flight.
  CounterState counters{};        // The counters session.
  std::size_t busy_count = 0;
  NetworkEnablement enablement{};

  friend bool operator==(const NetworkState&, const NetworkState&) = default;
};

// The network list as its controller drives it. Called on the controller thread only.
class NetworkView {
 public:
  NetworkView() = default;
  NetworkView(const NetworkView&) = delete;
  NetworkView& operator=(const NetworkView&) = delete;
  NetworkView(NetworkView&&) = delete;
  NetworkView& operator=(NetworkView&&) = delete;
  virtual ~NetworkView() = default;

  // The rows to show: immutable, shared.
  virtual void ShowRows(const std::shared_ptr<const services::NetworkRows>& rows) = 0;
  // Every name looked up so far in the run; an address absent or kAbandoned shows as numbers.
  virtual void ShowNames(const std::shared_ptr<const services::AddressNameMap>& names) = 0;
  // The counts to show beside the rows; null unless NetworkState::counters is counting.
  virtual void ShowCounters(
      const std::shared_ptr<const services::NetworkCounterTable>& counters) = 0;
  // Called when any field of the state changes.
  virtual void ShowState(const NetworkState& state) = 0;
};

// The network list's controller. While updates are live and the list is visible, it watches the
// endpoint tables at the update interval (NetworkService::Watch) and has each snapshot arranged
// against the snapshot shown before it (NetworkService::Arrange), so new, changed and closed rows
// are marked until the next snapshot shows. Paused (SetUpdates, which the view forwards from the
// Processes tab's Pause Updates), it keeps the newest snapshot and shows none; a resume shows the
// newest, marked against the rows shown before the pause. Hidden, nothing reads the tables, an
// arrangement in flight is canceled and applies nothing, a resume arranges nothing and nothing is
// looked up; shown again, the first snapshot marks nothing. A hide and a show cancel a Refresh Now
// in flight. The filter, the TCP, UDP and Listening switches and the sort are its state, applied
// off the controller thread; a sort by a counter column reads the counts shown when the arrangement
// starts. Refresh Now takes one snapshot, busy; the watch, the arrangements of new snapshots and
// the lookups are not busy. Resolve Addresses, the columns and the sort are saved through
// NetworkChoices before they take effect. When the tables a shown snapshot could not read differ
// from the last snapshot's and some failed, one notice names the error (kNetworkTableFailed).
//
// With Resolve Addresses on, the remote addresses of LookupScope's rows that have no final answer
// are looked up (NetworkService::Resolve), one request at a time; a changed set of addresses
// cancels the request in flight, which drops its queued lookups.
//
// The bytes and packets of each row come from the counters session (NetworkCounterTracker, as
// CounterSubscriber::kNetworkList), which the list counts with while it is visible.
//
// Confined to the controller thread; the services, `view` and `notices` outlive it.
class NetworkController final : public ControllerBase {
 public:
  // `choice` is the list's start: Resolve Addresses, the columns and the sort.
  NetworkController(services::NetworkService& service, services::NetworkCountersService& counters,
                    NetworkView& view, Notices& notices, services::NetworkChoices& choices,
                    std::chrono::milliseconds interval, const services::NetworkViewChoice& choice,
                    LookupScope scope = LookupScope::kOnScreen);
  NetworkController(const NetworkController&) = delete;
  NetworkController& operator=(const NetworkController&) = delete;
  NetworkController(NetworkController&&) = delete;
  NetworkController& operator=(NetworkController&&) = delete;
  ~NetworkController();

  // Shows the initial state, and watches once visible.
  void Start();
  // Shutdown step 1: every command disabled, the operations canceled, and no result applied from
  // here on. Idempotent.
  void Stop();

  // Commands; each does nothing while its enablement is off.
  void RefreshNow();
  void Cancel();
  void SetFilter(services::NetworkFilter filter);
  void SetResolve(bool resolve);
  void SetColumns(const snapshot::NetworkLayout& columns);
  // Sorts by `column`, ascending; a second click on the same column reverses it.
  void SortBy(snapshot::NetworkColumn column);

  // View input: live or paused, as the Processes tab's Pause Updates is.
  void SetUpdates(UpdateMode updates);

  // The update interval; a running watch restarts at it.
  void SetInterval(std::chrono::milliseconds interval);
  // View input: whether the list shows. The list starts hidden.
  void SetVisible(bool visible);
  // View input: the remote addresses of the rows on screen, looked up under kOnScreen while the
  // list shows.
  void ShowOnScreen(std::vector<snapshot::IpAddress> addresses);

  [[nodiscard]] const NetworkState& state() const noexcept { return published_; }

  // What the enablement rules (network_controller.cpp) read.
  struct EnablementInputs {
    bool stopped = false;
    bool refreshing = false;  // A Refresh Now in flight.
  };

 private:
  using Snapshot = std::shared_ptr<const snapshot::EndpointSnapshot>;

  void StartWatch();
  void StopWatch();
  // Cancels a Refresh Now in flight and drops its result.
  void CancelRefresh();
  void OnWatched(std::uint64_t generation, const Snapshot& snapshot);
  void OnTaken(std::uint64_t generation, Result<Snapshot> result);
  // Keeps `snapshot` when it is the newest; live or with `force`, arranges the newest.
  void Offer(const Snapshot& snapshot, bool force);
  // Arranges pair_: now, or after the arrangement in flight. Busy for a user change, which
  // supersedes the one in flight.
  void RequestArrangement(services::Busy busy);
  void StartArrangement(services::BusyGuard busy);
  void OnArranged(std::uint64_t generation,
                  Result<std::shared_ptr<const services::NetworkRows>> result);
  // Looks up the scope's addresses that have no final answer.
  void RequestNames();
  void CancelNames();
  void OnResolved(std::uint64_t generation,
                  Result<std::shared_ptr<const services::AddressNameMap>> result);
  // The tracker's state or table changed.
  void OnCounters();
  // The notice of a new set of failed tables in the shown snapshot (network_choices.cpp).
  void NoteFailures();
  [[nodiscard]] bool Enabled(NetworkCommand command) const;
  [[nodiscard]] EnablementInputs CurrentInputs() const;
  void Publish();

  services::NetworkService& service_;
  NetworkView& view_;
  Notices& notices_;
  services::NetworkChoices& choices_;
  std::chrono::milliseconds interval_;
  bool resolve_;
  snapshot::NetworkLayout columns_;
  std::optional<services::NetworkOrder> order_;
  LookupScope scope_;
  std::vector<snapshot::EndpointFamily> failed_;  // The tables the last notice was for.
  bool started_ = false;
  bool visible_ = false;
  UpdateMode updates_ = UpdateMode::kLive;
  services::NetworkFilter filter_;
  Snapshot newest_;  // The newest snapshot received since the list was last shown.
  Snapshot pair_;    // The snapshot the list shows or is about to; frozen while paused.
  // The snapshot of the rows shown, and the one they were marked against.
  Snapshot shown_;
  Snapshot marked_against_;
  std::shared_ptr<const services::NetworkRows> rows_;
  services::Ticket refresh_;
  std::optional<std::uint64_t> arranging_;  // The generation of the arrangement in flight.
  services::Ticket arrange_;
  bool queued_ = false;              // Another arrangement starts when it ends.
  services::BusyGuard queued_busy_;  // Held for a queued user change.
  std::vector<snapshot::IpAddress> on_screen_;
  std::shared_ptr<const services::AddressNameMap> names_;
  std::optional<std::uint64_t> resolving_;  // The generation of the lookup in flight.
  std::vector<snapshot::IpAddress> asked_;  // Its addresses.
  services::Ticket resolve_ticket_;
  std::wstring failure_;
  NetworkState published_;
  std::shared_ptr<const services::NetworkCounterTable> counters_shown_;
  NetworkCounterTracker counters_;  // Last: its callback reaches the members above.
};

}  // namespace qi::controllers
