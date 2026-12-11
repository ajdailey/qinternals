#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "qi/services/busy.h"
#include "qi/workers/generation.h"

namespace qi::controllers {

// A controller's enabled state per command, computed by the controller and rendered by the view.
// `Command` is an enum whose values are 0 to N - 1.
template <typename Command, std::size_t N>
class Enablement {
 public:
  [[nodiscard]] bool enabled(Command command) const { return flags_.at(Index(command)); }
  void Set(Command command, bool enabled) { flags_.at(Index(command)) = enabled; }

  friend bool operator==(const Enablement&, const Enablement&) = default;

 private:
  [[nodiscard]] static constexpr std::size_t Index(Command command) noexcept {
    return static_cast<std::size_t>(command);
  }
  std::array<bool, N> flags_{};
};

// What every controller keeps: a Generation per operation kind (0 to kinds - 1), the
// ActivityCounts its busy guards lower, and whether shutdown step 1 has stopped it. Confined to
// the controller thread; the counts are lowered from any thread and read here.
class ControllerBase {
 public:
  ControllerBase(const ControllerBase&) = delete;
  ControllerBase& operator=(const ControllerBase&) = delete;
  ControllerBase(ControllerBase&&) = delete;
  ControllerBase& operator=(ControllerBase&&) = delete;

  // Operations the user started and that have not finished: the busy cursor shows while above 0.
  [[nodiscard]] std::size_t busy_count() const noexcept { return counts_->busy(); }
  // Continuous operations holding a guard: the status bar's background count.
  [[nodiscard]] std::size_t background_count() const noexcept { return counts_->background(); }

 protected:
  explicit ControllerBase(std::size_t operation_kinds);
  ~ControllerBase() = default;

  // Starts an operation of `kind`: a result carrying an earlier generation is dropped.
  [[nodiscard]] std::uint64_t NextGeneration(std::size_t kind) {
    return generations_.at(kind).Next();
  }
  // False once stopped.
  [[nodiscard]] bool IsCurrent(std::size_t kind, std::uint64_t generation) const;
  // Raises the count of `kind`, and the busy count for Busy::kBusy, until the guard is released.
  [[nodiscard]] services::BusyGuard Enter(std::size_t kind, services::Busy busy) {
    return services::ActivityCounts::Enter(counts_, kind, busy);
  }
  [[nodiscard]] std::size_t in_flight(std::size_t kind) const { return counts_->in_flight(kind); }
  [[nodiscard]] bool stopped() const noexcept { return stopped_; }
  // Shutdown step 1: stopped from here on, and every generation moves on, so no result already
  // queued is applied.
  void MarkStopped();

  // Wraps a service callback so it runs only while this controller exists: a result queued on
  // the Dispatcher when the controller is destroyed is dropped. `callback` may capture `this`.
  template <typename Callback>
  [[nodiscard]] auto WhileAlive(Callback callback) const {
    return [alive = std::weak_ptr<const Alive>(alive_),
            wrapped = std::move(callback)](auto&&... arguments) mutable {
      if (!alive.expired()) {
        wrapped(std::forward<decltype(arguments)>(arguments)...);
      }
    };
  }

 private:
  struct Alive {};

  std::vector<workers::Generation> generations_;
  std::shared_ptr<services::ActivityCounts> counts_;
  std::shared_ptr<const Alive> alive_ = std::make_shared<const Alive>();
  bool stopped_ = false;
};

}  // namespace qi::controllers
