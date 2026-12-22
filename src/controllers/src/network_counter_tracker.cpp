#include "qi/controllers/network_counter_tracker.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

#include "qi/services/network_counters.h"
#include "qi/services/network_counters_service.h"

namespace qi::controllers {
namespace {

constexpr std::size_t kCount = 0;  // The one operation kind: the session's updates.

}  // namespace

NetworkCounterTracker::NetworkCounterTracker(services::NetworkCountersService& service,
                                             services::CounterSubscriber subscriber,
                                             Notices& notices, std::function<void()> changed)
    : ControllerBase(1),
      service_(service),
      subscriber_(subscriber),
      notices_(notices),
      changed_(std::move(changed)) {}

NetworkCounterTracker::~NetworkCounterTracker() {
  if (!stopped() && shown_list_) {
    service_.Stop(subscriber_);
  }
}

void NetworkCounterTracker::Show(std::chrono::milliseconds interval) {
  if (stopped() || shown_list_) {
    return;
  }
  shown_list_ = true;
  state_ = CounterState{.status = services::CounterStatus::kStarting};
  Count(interval);
  changed_();
}

void NetworkCounterTracker::Hide() {
  if (stopped() || !shown_list_) {
    return;
  }
  shown_list_ = false;
  service_.Stop(subscriber_);
  static_cast<void>(NextGeneration(kCount));
  state_ = CounterState{};
  newest_.reset();
  shown_.reset();
  changed_();
}

void NetworkCounterTracker::SetInterval(std::chrono::milliseconds interval) {
  if (!stopped() && shown_list_) {
    Count(interval);
  }
}

void NetworkCounterTracker::SetPaused(bool paused) {
  if (stopped() || paused == paused_) {
    return;
  }
  paused_ = paused;
  if (!paused_ && shown_ != newest_) {
    shown_ = newest_;
    changed_();
  }
}

void NetworkCounterTracker::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  if (shown_list_) {
    service_.Stop(subscriber_);
  }
}

void NetworkCounterTracker::Count(std::chrono::milliseconds interval) {
  service_.Count(
      subscriber_, interval, NextGeneration(kCount),
      WhileAlive([this](std::uint64_t generation, const services::CounterUpdate& update) {
        OnUpdate(generation, update);
      }));
}

void NetworkCounterTracker::OnUpdate(std::uint64_t generation,
                                     const services::CounterUpdate& update) {
  if (!IsCurrent(kCount, generation)) {
    return;
  }
  CounterState next{.status = update.status,
                    .since = update.since,
                    .events_lost = update.events_lost,
                    .failure = update.error ? update.error->ToString() : std::wstring()};
  const bool failed_now = next.status == services::CounterStatus::kUnavailable &&
                          state_.status != services::CounterStatus::kUnavailable;
  const bool state_changed = next != state_;
  state_ = std::move(next);
  newest_ = update.table;
  // Paused, the table shown stays, but the first one of a show is shown. A session that is
  // not counting shows no table, paused or not.
  const bool counting = state_.status == services::CounterStatus::kCounting;
  const bool table_changed = (!counting || !paused_ || !shown_) && shown_ != newest_;
  if (table_changed) {
    shown_ = newest_;
  }
  if (failed_now) {
    notices_.Notify(NoticeKind::kCountersUnavailable, state_.failure, true);
  }
  if (state_changed || table_changed) {
    changed_();
  }
}

}  // namespace qi::controllers
