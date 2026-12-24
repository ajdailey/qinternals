// DiskCounters over planted events: each process's bytes read and written and their rates, by the
// events' time stamps whatever order they arrive in.

#include "disk_counters.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>

#include "event_rates.h"
#include "qi/etw/kernel_disk.h"
#include "qi/native/performance_clock.h"
#include "qi/snapshot/process_activity.h"

namespace qi::services::detail {
namespace {

using etw::DiskDirection;
using std::chrono::milliseconds;

constexpr std::uint64_t kNow = 134'000'000'000'000'000;  // FILETIME.
// 10 MHz: a counter value counts in FILETIME units.
constexpr native::PerformanceClock kStart{
    .frequency = 10'000'000, .counter = 5'000'000'000, .system_time = kNow};
constexpr std::int64_t kTicksPerMs = 10'000;
constexpr milliseconds kSecond{1000};
constexpr std::uint32_t kReader = 100;
constexpr std::uint32_t kWriter = 200;
constexpr std::uint32_t kChunk = 4096;

[[nodiscard]] native::PerformanceClock After(milliseconds time) {
  const std::int64_t ticks = time.count() * kTicksPerMs;
  return {.frequency = kStart.frequency,
          .counter = kStart.counter + ticks,
          .system_time = kNow + static_cast<std::uint64_t>(ticks)};
}

[[nodiscard]] etw::DiskEvent Transfer(std::uint32_t pid, DiskDirection direction) {
  return {.direction = direction, .pid = pid, .size = kChunk};
}

TEST(DiskCountersTest, EachProcessHasItsBytesAndRates) {
  constexpr int kEvents = 10;
  DiskCounters counters(kStart);
  for (int i = kEvents - 1; i >= 0; --i) {  // The newest first.
    const std::int64_t at = After(kSecond * i / kEvents).counter;
    counters.Add(Transfer(kReader, DiskDirection::kRead), at);
    counters.Add(Transfer(kWriter, DiskDirection::kWrite), at);
    counters.Add(Transfer(kWriter, DiskDirection::kRead), at);
  }
  const std::shared_ptr<const snapshot::ProcessDisk> disk =
      counters.Publish(After(kLateEventWait + kSecond));
  constexpr std::uint64_t kAll = std::uint64_t{kEvents} * kChunk;
  EXPECT_EQ(disk->by_pid.size(), 2U);
  EXPECT_EQ(disk->by_pid.at(kReader), (snapshot::DiskCounts{.bytes_read = kAll,
                                                            .bytes_written = 0,
                                                            .read_rate = kAll,
                                                            .write_rate = 0,
                                                            .rated_from = kNow}));
  EXPECT_EQ(disk->by_pid.at(kWriter), (snapshot::DiskCounts{.bytes_read = kAll,
                                                            .bytes_written = kAll,
                                                            .read_rate = kAll,
                                                            .write_rate = kAll,
                                                            .rated_from = kNow}));
  EXPECT_EQ(disk->RateOf({.pid = kWriter, .create_time = 1}), 2 * kAll) << "read plus write";
}

// The system clock set back 5 h while a process transfers: its create time, from before the step,
// is later than the table's, and its rate shows in the next table. A PID used again after the step
// starts at 0.
TEST(DiskCountersTest, AClockSetBackKeepsARunningProcessesRate) {
  constexpr std::uint64_t kBack = 5 * std::uint64_t{36'000'000'000};
  DiskCounters counters(kStart);
  counters.Add(Transfer(kReader, DiskDirection::kRead), kStart.counter);
  native::PerformanceClock stepped = After(kLateEventWait + kSecond);
  stepped.system_time -= kBack;
  const auto disk = counters.Publish(stepped);
  EXPECT_EQ(disk->published, stepped.system_time);
  EXPECT_EQ(disk->RateOf({.pid = kReader, .create_time = kNow - 1}), kChunk);
  EXPECT_EQ(disk->RateOf({.pid = kReader, .create_time = stepped.system_time}), 0U);
}

// The totals are there at once; the rate waits for its interval's events, and one before the
// session's start is in no rate.
TEST(DiskCountersTest, RatesWaitForLateEvents) {
  DiskCounters counters(kStart);
  counters.StartRates(After(kSecond).counter);
  counters.Add(Transfer(kReader, DiskDirection::kRead), After(kSecond / 2).counter);
  counters.Add(Transfer(kReader, DiskDirection::kRead), After(kSecond).counter);
  const auto early = counters.Publish(After(kLateEventWait + kSecond));
  EXPECT_EQ(early->by_pid.at(kReader).bytes_read, 2 * kChunk);
  EXPECT_EQ(early->by_pid.at(kReader).read_rate, 0U);
  EXPECT_FALSE(early->rates_known);
  const auto rated = counters.Publish(After(kLateEventWait + (2 * kSecond)));
  EXPECT_EQ(rated->by_pid.at(kReader).read_rate, kChunk);
  EXPECT_TRUE(rated->rates_known);
}

}  // namespace
}  // namespace qi::services::detail
