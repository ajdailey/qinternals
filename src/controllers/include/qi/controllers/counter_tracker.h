#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "qi/controllers/controller_base.h"
#include "qi/controllers/notice.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/process_activity.h"

namespace qi::controllers {

// What a counters session shows, for NetworkState and ProcessesState.
struct CounterState {
  services::CounterStatus status = services::CounterStatus::kOff;
  std::chrono::system_clock::time_point since{};  // Counts run from here while counting.
  std::uint64_t events_lost = 0;
  std::wstring failure{};  // The error of kUnavailable.

  friend bool operator==(const CounterState&, const CounterState&) = default;
};

// One list's share of a counters session (a CountersService, as its CounterSubscriber): the list
// counts while it shows. A hide stops its counting and drops the updates in flight; the session
// stops once no list counts, and a later start counts from zero. Paused, the session runs on and
// `table`, with its `since` and `events_lost`, stays the one shown, over a hide and a new session
// too; while none with known rates (Table::rates_known) is shown, updates replace it. A resume
// shows the newest. The state of a show that kept a table is kCounting before its first update. A
// session that becomes unavailable sends one notice for that show. Continuous: no busy guard.
// Confined to the controller thread; the service and `notices` outlive it.
template <typename Table>
class CounterTracker final : public ControllerBase {
 public:
  // `changed` runs after an update or a resume changed the state or the table, not for Show and
  // Hide, whose caller reads both. `unavailable` is the notice of a session that becomes
  // unavailable.
  CounterTracker(services::CountersService<Table>& service, services::CounterSubscriber subscriber,
                 NoticeKind unavailable, Notices& notices, std::function<void()> changed);
  CounterTracker(const CounterTracker&) = delete;
  CounterTracker& operator=(const CounterTracker&) = delete;
  CounterTracker(CounterTracker&&) = delete;
  CounterTracker& operator=(CounterTracker&&) = delete;
  ~CounterTracker();

  // The list shows: it counts, updated every `interval`.
  void Show(std::chrono::milliseconds interval);
  // The list hides: it stops counting.
  void Hide();
  // While shown, the session keeps its counts and is updated every `interval` from here on.
  void SetInterval(std::chrono::milliseconds interval);
  void SetPaused(bool paused);
  // Shutdown step 1: the list stops counting, and no update applies from here on. Idempotent.
  void Stop();

  [[nodiscard]] const CounterState& state() const noexcept { return state_; }
  [[nodiscard]] bool shown() const noexcept { return shown_list_; }
  // Null unless counting, or paused with a table shown.
  [[nodiscard]] const std::shared_ptr<const Table>& table() const noexcept { return shown_.table; }
  // Which count table() is of, numbered from 1; 0 without a table. A show and an end of the
  // counting begin another.
  [[nodiscard]] std::uint64_t session() const noexcept { return shown_.table ? shown_.session : 0; }

 private:
  using Update = services::CounterUpdateOf<Table>;

  // The state of a show before its first update: counting where a pause kept a table.
  [[nodiscard]] CounterState InitialState() const;
  void Count(std::chrono::milliseconds interval);
  void OnUpdate(std::uint64_t generation, const Update& update);

  services::CountersService<Table>& service_;
  services::CounterSubscriber subscriber_;
  NoticeKind unavailable_;
  Notices& notices_;
  std::function<void()> changed_;
  bool shown_list_ = false;
  std::uint64_t session_ = 0;  // The current count's number.
  bool paused_ = false;
  CounterState state_;
  // A table, its session's start, the events lost by then and session().
  struct Counted {
    std::shared_ptr<const Table> table;
    std::chrono::system_clock::time_point since{};
    std::uint64_t events_lost = 0;
    std::uint64_t session = 0;
  };
  Counted newest_;
  Counted shown_;
};

extern template class CounterTracker<services::NetworkCounterTable>;
extern template class CounterTracker<snapshot::ProcessDisk>;

using NetworkCounterTracker = CounterTracker<services::NetworkCounterTable>;
using DiskCounterTracker = CounterTracker<snapshot::ProcessDisk>;

}  // namespace qi::controllers
