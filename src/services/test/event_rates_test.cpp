// EventRate and RateInterval over planted time stamps and arrivals: a steady stream delivered in
// batches up to kLateEventWait late gives the same rate at every update; the rates of consecutive
// intervals hold each byte once, at a slice edge too; an event later than the wait adds to no rate;
// an update with no newly closed slice keeps the rate; slices arriving out of order; the first
// interval starts at the session's start.

#include "event_rates.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "qi/native/performance_clock.h"

namespace qi::services::detail {
namespace {

using std::chrono::milliseconds;

constexpr native::PerformanceClock kClock{
    .frequency = 10'000'000, .counter = 5'000'000'000, .system_time = 0};
constexpr std::int64_t kTicksPerMs = kClock.frequency / 1000;

constexpr milliseconds kHalfSecond{500};
constexpr milliseconds kSecond{1000};
constexpr milliseconds kMoment{1};
constexpr std::uint64_t kSent = 100;  // Bytes of one planted event.
constexpr std::uint64_t kSlicesASecond = 10;

// The counter value `after` the session's start.
[[nodiscard]] constexpr std::int64_t At(milliseconds after) {
  return kClock.counter + (after.count() * kTicksPerMs);
}

struct Planted {
  milliseconds time{};
  milliseconds arrival{};
  std::uint64_t bytes = 0;
};

// Adds to `rate` the events of `stream`, in order of arrival, that arrived by `now`.
void Arrive(EventRate& rate, const RateInterval& interval, const std::vector<Planted>& stream,
            std::size_t& next, milliseconds now) {
  for (; next < stream.size() && stream.at(next).arrival <= now; ++next) {
    rate.Add(interval, At(stream.at(next).time), {.out = stream.at(next).bytes, .in = 0});
  }
}

constexpr std::uint64_t kStreamBytes = 1000;

// One event of kStreamBytes every 10 ms, handed over in batches at each second's end plus 1.1
// s: 1.1 s to 2.1 s after the event, as a session's 1 s flush timer does.
[[nodiscard]] std::vector<Planted> BatchedStream(std::size_t events) {
  constexpr milliseconds kEvery{10};
  constexpr milliseconds kDelay{1100};
  std::vector<Planted> stream;
  for (std::size_t i = 0; i < events; ++i) {
    const milliseconds time = kEvery * static_cast<int>(i);
    stream.push_back({.time = time,
                      .arrival = (kSecond * ((time / kSecond) + 1)) + kDelay,
                      .bytes = kStreamBytes});
  }
  return stream;
}

// The update times: every 500 ms, each up to 37 ms off its turn.
[[nodiscard]] std::vector<milliseconds> Updates(int count) {
  constexpr std::array<int, 4> kJitter{0, 37, 4, 21};
  std::vector<milliseconds> updates;
  for (int i = 1; i <= count; ++i) {
    updates.push_back((kHalfSecond * i) +
                      milliseconds{kJitter.at(static_cast<std::size_t>(i) % kJitter.size())});
  }
  return updates;
}

TEST(EventRatesTest, ASteadyStreamInLateBatchesHasASteadyRate) {
  constexpr std::size_t kEvents = 3000;  // 30 s.
  constexpr std::uint64_t kPerSecond = 100 * kStreamBytes;
  constexpr int kUpdates = 50;
  constexpr std::size_t kUnknown = 5;  // The updates before 3 s.
  const std::vector<Planted> stream = BatchedStream(kEvents);
  RateInterval interval(kClock);
  EventRate rate;
  std::size_t next = 0;
  std::size_t known = 0;
  for (const milliseconds now : Updates(kUpdates)) {
    Arrive(rate, interval, stream, next, now);
    interval.Advance(At(now));
    const ByteFlow shown = rate.Over(interval).per_second;
    if (interval.known()) {
      EXPECT_EQ(shown, (ByteFlow{.out = kPerSecond, .in = 0})) << now.count() << " ms";
      ++known;
    } else {
      EXPECT_EQ(shown, ByteFlow{});
      EXPECT_LT(now, kLateEventWait + kRateSlice);
    }
  }
  EXPECT_EQ(known, kUpdates - kUnknown);
}

// Events on each slice's first and last tick, and updates that are not a whole number of slices
// apart: the intervals' bytes add up to the stream's.
TEST(EventRatesTest, ConsecutiveIntervalsHoldEveryByteOnce) {
  constexpr int kSlices = 100;
  constexpr int kUpdates = 30;
  RateInterval interval(kClock);
  EventRate rate;
  std::uint64_t planted = 0;
  // A rate over n slices is whole: the bytes are a multiple of every n below 10.
  constexpr std::uint64_t kDivisible = 2520;
  std::uint64_t bytes = kDivisible;
  for (int i = 0; i < kSlices; ++i) {
    const std::int64_t first = At(kRateSlice * i);
    const std::int64_t last = At(kRateSlice * (i + 1)) - 1;
    for (const std::int64_t timestamp : {first, last}) {
      rate.Add(interval, timestamp, {.out = 0, .in = bytes});
      planted += bytes;
      bytes += kDivisible;
    }
  }
  std::uint64_t held = 0;
  std::int64_t end = interval.end();
  for (const milliseconds now : Updates(kUpdates)) {
    interval.Advance(At(now));
    if (interval.end() == end) {
      continue;
    }
    EXPECT_EQ(interval.first(), end) << "no gap and no overlap";
    end = interval.end();
    const auto slices = static_cast<std::uint64_t>(interval.end() - interval.first());
    held += rate.Over(interval).per_second.in * slices / kSlicesASecond;
  }
  EXPECT_EQ(held, planted);
}

TEST(EventRatesTest, AnEventLaterThanTheWaitAddsToNoRate) {
  RateInterval interval(kClock);
  EventRate rate;
  interval.Advance(At(kLateEventWait + kHalfSecond));
  EXPECT_EQ(rate.Over(interval).per_second, ByteFlow{});
  rate.Add(interval, At(kHalfSecond - kMoment), {.out = kStreamBytes, .in = 0});
  rate.Add(interval, At(kHalfSecond), {.out = kSent, .in = 0});
  interval.Advance(At(kLateEventWait + kSecond));
  EXPECT_EQ(rate.Over(interval).per_second, (ByteFlow{.out = 2 * kSent, .in = 0}))
      << "the open slice's alone";
}

TEST(EventRatesTest, AnUpdateWithNoSliceClosedKeepsTheRate) {
  RateInterval interval(kClock);
  EventRate rate;
  rate.Add(interval, At(milliseconds{0}), {.out = 0, .in = kSent});
  interval.Advance(At(kLateEventWait + kHalfSecond));
  const ByteFlow first = rate.Over(interval).per_second;
  EXPECT_EQ(first, (ByteFlow{.out = 0, .in = 2 * kSent}));
  interval.Advance(At(kLateEventWait + kHalfSecond + kRateSlice - kMoment));
  EXPECT_EQ(rate.Over(interval).per_second, first);
  interval.Advance(At(kLateEventWait + kHalfSecond + kRateSlice));
  EXPECT_EQ(rate.Over(interval).per_second, ByteFlow{});
}

TEST(EventRatesTest, SlicesOutOfOrderAddUp) {
  constexpr int kNextInterval = 9;
  RateInterval interval(kClock);
  EventRate rate;
  for (const int slice : {3, 1, 2, 1, kNextInterval, 3}) {
    rate.Add(interval, At(kRateSlice * slice), {.out = kSent, .in = 0});
  }
  interval.Advance(At(kLateEventWait + kHalfSecond));
  EXPECT_EQ(rate.Over(interval).per_second, (ByteFlow{.out = kSlicesASecond * kSent, .in = 0}))
      << "five events in half a second";
  interval.Advance(At(kLateEventWait + kSecond));
  EXPECT_EQ(rate.Over(interval).per_second, (ByteFlow{.out = 2 * kSent, .in = 0}));
}

// The start is inside slice 1, so slice 2 is the first whole one.
TEST(EventRatesTest, TheFirstIntervalStartsAtTheSessionsStart) {
  RateInterval interval(kClock);
  EventRate rate;
  rate.Add(interval, At(kMoment), {.out = kStreamBytes, .in = 0});
  interval.Start(At(kRateSlice + kMoment));
  EXPECT_FALSE(interval.known());
  rate.Add(interval, At(kRateSlice + (2 * kMoment)), {.out = kStreamBytes, .in = 0});
  rate.Add(interval, At(2 * kRateSlice), {.out = kSent, .in = 0});
  interval.Advance(At(kLateEventWait + (4 * kRateSlice)));
  EXPECT_TRUE(interval.known());
  EXPECT_EQ(rate.Over(interval).per_second, (ByteFlow{.out = kSent * kSlicesASecond / 2, .in = 0}))
      << "one event in two slices";
}

// A key whose events ended keeps no storage once the last one is in a rate.
TEST(EventRatesTest, AnEndedKeyReleasesItsSlices) {
  constexpr int kSlices = 40;
  RateInterval interval(kClock);
  EventRate rate;
  for (int i = 0; i < kSlices; ++i) {
    rate.Add(interval, At(i * kRateSlice), {.out = kSent, .in = 0});
  }
  EXPECT_GE(rate.slice_capacity(), static_cast<std::size_t>(kSlices));
  interval.Advance(At(kLateEventWait + (kSlices * kRateSlice)));
  EXPECT_NE(rate.Over(interval).per_second.out, 0U);
  EXPECT_EQ(rate.slice_capacity(), 0U);
}

// The time of the interval's earliest byte, whatever order its events arrive in; an event without
// bytes has none.
TEST(EventRatesTest, TheRateSaysWhenItsEarliestByteWas) {
  RateInterval interval(kClock);
  EventRate rate;
  rate.Add(interval, At(milliseconds{0}), {});
  rate.Add(interval, At(3 * kRateSlice), {.out = kSent, .in = 0});
  rate.Add(interval, At(kRateSlice + (2 * kMoment)), {.out = 0, .in = kSent});
  rate.Add(interval, At(kRateSlice + kMoment), {.out = kSent, .in = 0});
  rate.Add(interval, At(kRateSlice + (3 * kMoment)), {.out = kSent, .in = 0});
  interval.Advance(At(kLateEventWait + kHalfSecond));
  EXPECT_EQ(rate.Over(interval).from, At(kRateSlice + kMoment));
  interval.Advance(At(kLateEventWait + kSecond));
  EXPECT_EQ(rate.Over(interval).from, std::nullopt);
}

TEST(EventRatesTest, ATimeStampHasItsSystemTime) {
  constexpr std::uint64_t kFileTimePerSecond = 10'000'000;
  constexpr std::uint64_t kNow = 134'000'000'000'000'000;
  constexpr std::int64_t kFrequency = 3'000'000;
  constexpr std::int64_t kCounter = 90 * kFrequency;
  const native::PerformanceClock clock{
      .frequency = kFrequency, .counter = kCounter, .system_time = kNow};
  EXPECT_EQ(SystemTimeAt(clock, kCounter - (2 * kFrequency)), kNow - (2 * kFileTimePerSecond));
  EXPECT_EQ(SystemTimeAt(clock, kCounter + kFrequency), kNow + kFileTimePerSecond);
  EXPECT_EQ(SystemTimeAt({.frequency = 1, .counter = 2, .system_time = 1}, 1), 0U);
}

}  // namespace
}  // namespace qi::services::detail
