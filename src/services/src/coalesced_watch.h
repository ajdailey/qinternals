#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "qi/services/operation.h"
#include "qi/workers/dispatcher.h"

namespace qi::services::detail {

// A continuous operation's deliveries, coalesced: Offer, on any thread, keeps the newest value and
// posts one delivery at a time through the Dispatcher, as a task named `name`; the delivery runs
// the controller's Updates with the newest value and the watch's generation. Copies share one
// state, so a listener that outlives the service keeps it alive. Watch and Stop run on the
// controller thread. A task that must not deliver past a Stop takes Epoch when it is submitted and
// offers through OfferFrom, which drops the value once a Stop has come since. The Dispatcher
// outlives every copy.
template <typename T>
class CoalescedWatch {
 public:
  CoalescedWatch(workers::Dispatcher& dispatcher, workers::TaskName name)
      : state_(std::make_shared<State>(dispatcher, name)) {}

  // Replaces the callback and the generation; later offers reach `updates`.
  void Watch(std::uint64_t generation, Updates<T> updates) const {
    state_->updates = std::make_shared<Updates<T>>(std::move(updates));
    const std::scoped_lock lock(state_->mutex);
    state_->watching = true;
    state_->generation = generation;
  }

  // Drops the pending value; a delivery already posted delivers nothing.
  void Stop() const {
    {
      const std::scoped_lock lock(state_->mutex);
      state_->watching = false;
      state_->pending.reset();
      ++state_->epoch;
    }
    state_->updates.reset();
  }

  // The number of Stop calls so far.
  [[nodiscard]] std::uint64_t Epoch() const {
    const std::scoped_lock lock(state_->mutex);
    return state_->epoch;
  }

  void Offer(T value) const { OfferIf(std::nullopt, std::move(value)); }

  // Offer, unless a Stop came after Epoch returned `epoch`.
  void OfferFrom(std::uint64_t epoch, T value) const { OfferIf(epoch, std::move(value)); }

 private:
  void OfferIf(std::optional<std::uint64_t> epoch, T value) const {
    {
      const std::scoped_lock lock(state_->mutex);
      if (!state_->watching || (epoch && *epoch != state_->epoch)) {
        return;
      }
      state_->pending = std::move(value);
      if (state_->posted) {
        return;
      }
      state_->posted = true;
    }
    try {
      state_->dispatcher->Post(state_->name, [state = state_] { DeliverPending(state); });
    } catch (...) {
      const std::scoped_lock lock(state_->mutex);
      state_->posted = false;  // Out of memory: the next offer posts again.
    }
  }

  struct State {
    State(workers::Dispatcher& sink, workers::TaskName task) : dispatcher(&sink), name(task) {}

    workers::Dispatcher* dispatcher;
    workers::TaskName name;
    std::mutex mutex;  // Guards the members below; held for no call.
    bool watching = false;
    std::uint64_t generation = 0;
    std::uint64_t epoch = 0;   // Stop calls so far.
    std::optional<T> pending;  // The newest value not yet delivered.
    bool posted = false;       // A delivery is queued on the Dispatcher.
    // The controller's callback, touched on the controller thread only; shared so a delivery
    // keeps it while the callback replaces or stops the watch.
    std::shared_ptr<Updates<T>> updates;
  };

  // Runs on the controller thread: delivers the newest pending value.
  static void DeliverPending(const std::shared_ptr<State>& state) {
    std::optional<T> value;
    std::uint64_t generation = 0;
    {
      const std::scoped_lock lock(state->mutex);
      state->posted = false;
      if (!state->watching) {
        return;
      }
      value = std::exchange(state->pending, std::nullopt);
      generation = state->generation;
    }
    const std::shared_ptr<Updates<T>> updates = state->updates;
    if (value && updates && *updates) {
      (*updates)(generation, *value);
    }
  }

  std::shared_ptr<State> state_;
};

}  // namespace qi::services::detail
