// ProcessActivity::RateOf: a PID the session did not count has no rate; a PID used again starts at
// 0 until a rate holds only the new process's bytes; a create time from before the system clock was
// set back does not count as one.

#include "qi/snapshot/process_activity.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>

namespace qi::snapshot {
namespace {

constexpr std::uint32_t kPid = 700;
constexpr std::uint64_t kCreated = 5000;
constexpr std::uint64_t kRead = 30;
constexpr std::uint64_t kWritten = 12;
constexpr std::uint64_t kSecond = 10'000'000;  // FILETIME units.
constexpr std::uint64_t kHour = 3600 * kSecond;
constexpr std::uint64_t kNow = 134'000'000'000'000'000;

TEST(ProcessActivityTest, APidUsedAgainStartsAtZero) {
  ProcessDisk disk;
  disk.by_pid[kPid] = {.read_rate = kRead, .write_rate = kWritten, .rated_from = kCreated};
  EXPECT_EQ(disk.RateOf({.pid = kPid, .create_time = kCreated}), kRead + kWritten);
  EXPECT_EQ(disk.RateOf({.pid = kPid, .create_time = kCreated + 1}), 0U)
      << "the rate holds a byte from before the process";
  EXPECT_EQ(disk.RateOf({.pid = kPid, .create_time = 0}), kRead + kWritten)
      << "an unknown create time";
  EXPECT_EQ(disk.RateOf({.pid = kPid + 1, .create_time = kCreated}), std::nullopt);
}

// The clock set back 5 h: a create time from before the step is hours after the table's.
template <typename Counts>
void ExpectAStepBackKeepsTheRate(const Counts& counts) {
  ProcessActivity<Counts> activity;
  activity.by_pid[kPid] = counts;
  activity.by_pid[kPid].rated_from = kNow - (3 * kSecond);
  activity.published = kNow;
  const auto rate_of = [&activity](std::uint64_t create_time) {
    return activity.RateOf({.pid = kPid, .create_time = create_time});
  };
  EXPECT_EQ(rate_of(kNow + (5 * kHour) - (60 * kSecond)), kRead + kWritten);
  EXPECT_EQ(rate_of(kNow + (60 * kSecond) + 1), kRead + kWritten);
  EXPECT_EQ(rate_of(kNow + (60 * kSecond)), 0U) << "a PID used again after the table";
  EXPECT_EQ(rate_of(kNow - kSecond), 0U) << "a PID used again";
}

TEST(ProcessActivityTest, AClockSetBackHidesNoRunningProcessesRate) {
  ExpectAStepBackKeepsTheRate(DiskCounts{.read_rate = kRead, .write_rate = kWritten});
  ExpectAStepBackKeepsTheRate(TrafficCounts{.send_rate = kWritten, .receive_rate = kRead});
}

}  // namespace
}  // namespace qi::snapshot
