#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace qi::services {

class BusyGuard;

// Whether an operation raises the busy count: kBusy for one the user started, kContinuous for
// ambient and lazy work, which shows in the status bar instead of the busy cursor.
enum class Busy : std::uint8_t { kBusy, kContinuous };

// One controller's operations in flight: the busy count, the background count (continuous
// operations holding a guard) and a count per operation kind (0 to kinds - 1). A BusyGuard raises
// them when made and lowers them once, on any thread; the controller reads them on its own thread.
class ActivityCounts {
 public:
  explicit ActivityCounts(std::size_t kinds) : in_flight_(kinds) {}

  // Raises the count of `kind`, and the busy count for Busy::kBusy, until the guard is released.
  // Throws std::out_of_range for a kind past the count.
  [[nodiscard]] static BusyGuard Enter(const std::shared_ptr<ActivityCounts>& counts,
                                       std::size_t kind, Busy busy);

  [[nodiscard]] std::size_t busy() const noexcept { return busy_.load(); }
  [[nodiscard]] std::size_t background() const noexcept { return background_.load(); }
  // Throws std::out_of_range for a kind past the count.
  [[nodiscard]] std::size_t in_flight(std::size_t kind) const { return in_flight_.at(kind).load(); }

 private:
  friend class BusyGuard;

  std::atomic<std::size_t> busy_{0};
  std::atomic<std::size_t> background_{0};
  std::vector<std::atomic<std::size_t>> in_flight_;
};

// One operation's share of its controller's ActivityCounts, lowered by Release or the
// destructor, whichever comes first, on any thread: every exit path of the operation, a failure,
// a cancel and a dropped task included. Move-only; an empty guard lowers nothing.
class BusyGuard {
 public:
  BusyGuard() noexcept = default;
  BusyGuard(BusyGuard&& other) noexcept;
  BusyGuard& operator=(BusyGuard&& other) noexcept;
  BusyGuard(const BusyGuard&) = delete;
  BusyGuard& operator=(const BusyGuard&) = delete;
  ~BusyGuard() { Release(); }

  void Release() noexcept;
  [[nodiscard]] bool held() const noexcept { return counts_ != nullptr; }
  // True while the guard holds a share of the busy count.
  [[nodiscard]] bool raises_busy() const noexcept { return held() && busy_ == Busy::kBusy; }

 private:
  friend class ActivityCounts;
  BusyGuard(std::shared_ptr<ActivityCounts> counts, std::size_t kind, Busy busy) noexcept
      : counts_(std::move(counts)), kind_(kind), busy_(busy) {}

  std::shared_ptr<ActivityCounts> counts_;
  std::size_t kind_ = 0;
  Busy busy_ = Busy::kContinuous;
};

}  // namespace qi::services
