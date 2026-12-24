// ProcessActivity::RateOf: a PID the session did not count has no rate, and a PID used again
// starts at 0 until a rate holds only the new process's bytes.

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

}  // namespace
}  // namespace qi::snapshot
