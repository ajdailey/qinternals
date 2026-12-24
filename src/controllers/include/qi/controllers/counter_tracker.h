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
// `table` stays the one shown at the pause (or the first of a show, when none was shown); a resume
// shows the newest. A session that becomes unavailable sends one notice for that show. Continuous:
// no busy guard. Confined to the controller thread; the service and `notices` outlive it.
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
  // Null unless counting.
  [[nodiscard]] const std::shared_ptr<const Table>& table() const noexcept { return shown_; }

 private:
  using Update = services::CounterUpdateOf<Table>;

  void Count(std::chrono::milliseconds interval);
  void OnUpdate(std::uint64_t generation, const Update& update);

  services::CountersService<Table>& service_;
  services::CounterSubscriber subscriber_;
  NoticeKind unavailable_;
  Notices& notices_;
  std::function<void()> changed_;
  bool shown_list_ = false;
  bool paused_ = false;
  CounterState state_;
  std::shared_ptr<const Table> newest_;
  std::shared_ptr<const Table> shown_;
};

extern template class CounterTracker<services::NetworkCounterTable>;
extern template class CounterTracker<snapshot::ProcessDisk>;

using NetworkCounterTracker = CounterTracker<services::NetworkCounterTable>;
using DiskCounterTracker = CounterTracker<snapshot::ProcessDisk>;

}  // namespace qi::controllers
