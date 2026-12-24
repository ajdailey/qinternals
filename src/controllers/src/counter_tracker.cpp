#include "qi/controllers/counter_tracker.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/process_activity.h"

namespace qi::controllers {
namespace {

constexpr std::size_t kCount = 0;  // The one operation kind: the session's updates.

}  // namespace

template <typename Table>
CounterTracker<Table>::CounterTracker(services::CountersService<Table>& service,
                                      services::CounterSubscriber subscriber,
                                      NoticeKind unavailable, Notices& notices,
                                      std::function<void()> changed)
    : ControllerBase(1),
      service_(service),
      subscriber_(subscriber),
      unavailable_(unavailable),
      notices_(notices),
      changed_(std::move(changed)) {}

template <typename Table>
CounterTracker<Table>::~CounterTracker() {
  if (!stopped() && shown_list_) {
    service_.Stop(subscriber_);
  }
}

template <typename Table>
void CounterTracker<Table>::Show(std::chrono::milliseconds interval) {
  if (stopped() || shown_list_) {
    return;
  }
  shown_list_ = true;
  ++session_;
  state_ = InitialState();
  Count(interval);
}

template <typename Table>
void CounterTracker<Table>::Hide() {
  if (stopped() || !shown_list_) {
    return;
  }
  shown_list_ = false;
  service_.Stop(subscriber_);
  static_cast<void>(NextGeneration(kCount));
  state_ = CounterState{};
  newest_ = {};
  if (!paused_) {
    shown_ = {};
  }
}

template <typename Table>
void CounterTracker<Table>::SetInterval(std::chrono::milliseconds interval) {
  if (!stopped() && shown_list_) {
    Count(interval);
  }
}

template <typename Table>
void CounterTracker<Table>::SetPaused(bool paused) {
  if (stopped() || paused == paused_) {
    return;
  }
  paused_ = paused;
  if (!paused_ && shown_.table != newest_.table) {
    shown_ = newest_;
    if (state_.status == services::CounterStatus::kCounting) {
      state_ = InitialState();
    }
    changed_();
  }
}

template <typename Table>
void CounterTracker<Table>::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  if (shown_list_) {
    service_.Stop(subscriber_);
  }
}

template <typename Table>
CounterState CounterTracker<Table>::InitialState() const {
  if (shown_.table) {
    return {.status = services::CounterStatus::kCounting,
            .since = shown_.since,
            .events_lost = shown_.events_lost};
  }
  return {.status = services::CounterStatus::kStarting};
}

template <typename Table>
void CounterTracker<Table>::Count(std::chrono::milliseconds interval) {
  service_.Count(subscriber_, interval, NextGeneration(kCount),
                 WhileAlive([this](std::uint64_t generation, const Update& update) {
                   OnUpdate(generation, update);
                 }));
}

template <typename Table>
void CounterTracker<Table>::OnUpdate(std::uint64_t generation, const Update& update) {
  if (!IsCurrent(kCount, generation)) {
    return;
  }
  CounterState next{.status = update.status,
                    .since = update.since,
                    .events_lost = update.events_lost,
                    .failure = update.error ? update.error->ToString() : std::wstring()};
  const bool failed_now = next.status == services::CounterStatus::kUnavailable &&
                          state_.status != services::CounterStatus::kUnavailable;
  newest_ = {.table = update.table,
             .since = update.since,
             .events_lost = update.events_lost,
             .session = session_};
  // Paused, the table shown stays once its rates are known: a session's first tables have none. A
  // session that is not counting shows no table, paused or not.
  const bool counting = next.status == services::CounterStatus::kCounting;
  if (!counting) {
    ++session_;
  }
  const bool takes = !counting || !paused_ || !shown_.table || !shown_.table->rates_known;
  const bool table_changed = takes && shown_.table != newest_.table;
  if (takes) {
    shown_ = newest_;
  } else {
    next.since = shown_.since;
    next.events_lost = shown_.events_lost;
  }
  const bool state_changed = next != state_;
  state_ = std::move(next);
  if (failed_now) {
    notices_.Notify(unavailable_, state_.failure, true);
  }
  if (state_changed || table_changed) {
    changed_();
  }
}

template class CounterTracker<services::NetworkCounterTable>;
template class CounterTracker<snapshot::ProcessDisk>;

}  // namespace qi::controllers
