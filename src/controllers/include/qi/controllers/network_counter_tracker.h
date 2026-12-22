#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "qi/controllers/controller_base.h"
#include "qi/controllers/notice.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_counters_service.h"

namespace qi::controllers {

// What the counters show, for NetworkState and ProcessesState.
struct CounterState {
  services::CounterStatus status = services::CounterStatus::kOff;
  std::chrono::system_clock::time_point since{};  // Counts run from here while counting.
  std::uint64_t events_lost = 0;
  std::wstring failure{};  // The error of kUnavailable.

  friend bool operator==(const CounterState&, const CounterState&) = default;
};

// One list's share of the counters session (NetworkCountersService, as its CounterSubscriber):
// the list counts while it shows. A hide stops its counting and drops the updates in flight; the
// session stops once no list counts, and a later start counts from zero. Paused, the session runs
// on and `table` stays the one shown at the pause (or the first of a show, when none was shown); a
// resume shows the newest. A session that becomes unavailable sends one notice for that show.
// Continuous: no busy guard. Confined to the controller thread; the service and `notices` outlive
// it.
class NetworkCounterTracker final : public ControllerBase {
 public:
  // `changed` runs after the state or the table changed.
  NetworkCounterTracker(services::NetworkCountersService& service,
                        services::CounterSubscriber subscriber, Notices& notices,
                        std::function<void()> changed);
  NetworkCounterTracker(const NetworkCounterTracker&) = delete;
  NetworkCounterTracker& operator=(const NetworkCounterTracker&) = delete;
  NetworkCounterTracker(NetworkCounterTracker&&) = delete;
  NetworkCounterTracker& operator=(NetworkCounterTracker&&) = delete;
  ~NetworkCounterTracker();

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
  [[nodiscard]] const std::shared_ptr<const services::NetworkCounterTable>& table() const noexcept {
    return shown_;
  }

 private:
  void Count(std::chrono::milliseconds interval);
  void OnUpdate(std::uint64_t generation, const services::CounterUpdate& update);

  services::NetworkCountersService& service_;
  services::CounterSubscriber subscriber_;
  Notices& notices_;
  std::function<void()> changed_;
  bool shown_list_ = false;
  bool paused_ = false;
  CounterState state_;
  std::shared_ptr<const services::NetworkCounterTable> newest_;
  std::shared_ptr<const services::NetworkCounterTable> shown_;
};

}  // namespace qi::controllers
