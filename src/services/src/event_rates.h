#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "qi/native/performance_clock.h"

namespace qi::services::detail {

// Event time is counted in slices of this length, and a rate covers whole slices.
inline constexpr std::chrono::milliseconds kRateSlice{100};
// How long a slice stays open for its events. A session with the 1 s flush timer hands over its
// partly filled buffers up to about 2.1 s after their events (measured on 26300 at a low event
// rate: median 1.38 s, 99th percentile 2.01 s, longest 2.11 s).
inline constexpr std::chrono::milliseconds kLateEventWait{2500};

// Bytes in both directions, or their rates per second: sent and received, or written and read.
struct ByteFlow {
  std::uint64_t out = 0;
  std::uint64_t in = 0;

  friend bool operator==(const ByteFlow&, const ByteFlow&) = default;
};

// A rate, and when its earliest byte was.
struct FlowRate {
  ByteFlow per_second;
  std::optional<std::int64_t> from;  // A time stamp; nullopt without a byte.

  friend bool operator==(const FlowRate&, const FlowRate&) = default;
};

// The FILETIME at `timestamp`, a counter value of `clock`'s; 0 for one before 1601.
[[nodiscard]] std::uint64_t SystemTimeAt(const native::PerformanceClock& clock,
                                         std::int64_t timestamp) noexcept;

// The stretch of event time the shown rates cover, in slices of kRateSlice. Each Advance moves it
// on to the slices closed since the last one, so consecutive intervals neither overlap nor leave a
// gap: a byte counts in one rate, that of its event's time stamp, whenever the event arrives within
// kLateEventWait. The first interval starts at the first whole slice after the session's start.
class RateInterval {
 public:
  // Every counter value given later is of `clock`.
  explicit RateInterval(const native::PerformanceClock& clock);

  // The session's providers are enabled at `now`: the first interval starts here, since earlier
  // slices may lack events. Before the first Advance.
  void Start(std::int64_t now) noexcept;

  // The slice of an event's time stamp (native::EtwEvent::timestamp).
  [[nodiscard]] std::int64_t SliceOf(std::int64_t timestamp) const noexcept {
    return timestamp / slice_ticks_;
  }
  // Moves on to the slices that ended kLateEventWait or longer before `now`. With none closed since
  // the last call, nothing moves.
  void Advance(std::int64_t now) noexcept;

  // Whether a rate is known: false until the first slices have closed.
  [[nodiscard]] bool known() const noexcept { return end_ > first_; }
  [[nodiscard]] std::int64_t first() const noexcept { return first_; }
  // Slices before this one are closed: what they held is in a rate already.
  [[nodiscard]] std::int64_t end() const noexcept { return end_; }
  // `bytes` of this interval as bytes per second.
  [[nodiscard]] std::uint64_t PerSecond(std::uint64_t bytes) const noexcept;

 private:
  std::int64_t frequency_;
  std::int64_t slice_ticks_;
  std::int64_t wait_ticks_;
  std::int64_t first_ = 0;  // The interval's first slice,
  std::int64_t end_ = 0;    // and the one past its last.
};

// One key's bytes that no rate holds yet, by slice, and its rate over the last interval.
class EventRate {
 public:
  // `timestamp`: the event's (native::EtwEvent::timestamp). An event of a closed slice is in
  // no rate: it came later than kLateEventWait.
  void Add(const RateInterval& interval, std::int64_t timestamp, const ByteFlow& bytes);
  // The rate over `interval`, which takes its bytes out of the open slices. Again for the same
  // interval: the same rate.
  [[nodiscard]] FlowRate Over(const RateInterval& interval);
  // The slices there is storage for: 0 once Over has taken every slice.
  [[nodiscard]] std::size_t slice_capacity() const noexcept { return open_.capacity(); }

 private:
  struct Slice {
    std::int64_t index = 0;
    ByteFlow bytes;
    std::optional<std::int64_t> from;  // The time stamp of its earliest byte.
  };

  std::vector<Slice> open_;  // In slice order; slices with no event are absent.
  std::int64_t taken_ = 0;   // RateInterval::end of the last Over.
  FlowRate rate_;
};

}  // namespace qi::services::detail
