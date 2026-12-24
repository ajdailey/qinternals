#include "event_rates.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <ranges>

#include "qi/native/performance_clock.h"

namespace qi::services::detail {
namespace {

// `span` in counter ticks at `frequency` ticks per second, at least 1.
[[nodiscard]] std::int64_t TicksOf(std::chrono::milliseconds span, std::int64_t frequency) {
  constexpr std::int64_t kPerSecond = 1000;
  return std::max<std::int64_t>(frequency * span.count() / kPerSecond, 1);
}

}  // namespace

RateInterval::RateInterval(const native::PerformanceClock& clock)
    : frequency_(clock.frequency),
      slice_ticks_(TicksOf(kRateSlice, clock.frequency)),
      wait_ticks_(TicksOf(kLateEventWait, clock.frequency)) {
  Start(clock.counter);
}

void RateInterval::Start(std::int64_t now) noexcept {
  first_ = SliceOf(now) + (now % slice_ticks_ != 0 ? 1 : 0);
  end_ = first_;
}

void RateInterval::Advance(std::int64_t now) noexcept {
  const std::int64_t closed = SliceOf(now - wait_ticks_);
  if (closed > end_) {
    first_ = end_;
    end_ = closed;
  }
}

std::uint64_t RateInterval::PerSecond(std::uint64_t bytes) const noexcept {
  if (!known()) {
    return 0;
  }
  const double seconds =
      static_cast<double>((end_ - first_) * slice_ticks_) / static_cast<double>(frequency_);
  return static_cast<std::uint64_t>(std::llround(static_cast<double>(bytes) / seconds));
}

void EventRate::Add(std::int64_t slice, const ByteFlow& bytes) {
  // Events arrive nearly in time order, so the slice is at or near the back.
  const auto after = std::ranges::find_if(
      open_ | std::views::reverse, [slice](const Slice& open) { return open.index <= slice; });
  auto at = after.base();
  if (at == open_.begin() || std::prev(at)->index != slice) {
    at = std::next(open_.insert(at, Slice{.index = slice, .bytes = {}}));
  }
  ByteFlow& sum = std::prev(at)->bytes;
  sum.out += bytes.out;
  sum.in += bytes.in;
}

ByteFlow EventRate::Over(const RateInterval& interval) {
  if (taken_ == interval.end()) {
    return rate_;
  }
  taken_ = interval.end();
  const auto closed = std::ranges::find_if(
      open_, [&interval](const Slice& open) { return open.index >= interval.end(); });
  ByteFlow sum;
  for (const Slice& slice : std::ranges::subrange(open_.begin(), closed)) {
    if (slice.index >= interval.first()) {  // Neither too late nor before the session's start.
      sum.out += slice.bytes.out;
      sum.in += slice.bytes.in;
    }
  }
  open_.erase(open_.begin(), closed);
  rate_ = {.out = interval.PerSecond(sum.out), .in = interval.PerSecond(sum.in)};
  return rate_;
}

}  // namespace qi::services::detail
