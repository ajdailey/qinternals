// DiskCounting on Workers with a ManualDispatcher and a fake CounterSource, as the Processes tab's
// Disk column counts: 50 hide-show turns keep one session and its counts; the last Stop ends it;
// unelevated, none is attempted; a failed start and a failed task name the disk counters; a PID
// used again starts at 0. What both kinds share is NetworkCountingTest's.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>

#include "counting.h"
#include "counting_fakes.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/kernel_disk.h"
#include "qi/native/etw_calls.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/snapshot/process_activity.h"

namespace qi::services::detail {
namespace {

constexpr CounterSubscriber kProcesses = CounterSubscriber::kProcessList;
constexpr std::uint32_t kPid = 4100;
constexpr std::uint32_t kSize = 65536;

[[nodiscard]] etw::DiskEvent Read() {
  return {.direction = etw::DiskDirection::kRead, .pid = kPid, .size = kSize};
}

class DiskCountingTest : public CountingFixture<DiskSessionKind> {
 public:
  // The latest update's bytes read by kPid; 0 without a table.
  [[nodiscard]] std::uint64_t BytesRead() const {
    if (updates_.empty() || !updates_.back().table) {
      return 0;
    }
    const auto& by_pid = updates_.back().table->by_pid;
    const auto found = by_pid.find(kPid);
    return found == by_pid.end() ? 0 : found->second.bytes_read;
  }
};

TEST_F(DiskCountingTest, FiftyHideShowTurnsKeepOneSessionAndItsCounts) {
  constexpr int kTurns = 50;
  const auto counting = Make();
  Count(*counting, kProcesses);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  record_->sink(Read(), kClockStart);
  for (int i = 0; i < kTurns; ++i) {
    counting->Stop(kProcesses);
    Count(*counting, kProcesses);
    static_cast<void>(dispatcher_.Drain());  // The posted stop finds the session wanted.
  }
  ASSERT_TRUE(DrainUntil([this] { return BytesRead() != 0; }));
  EXPECT_EQ(BytesRead(), kSize);
  EXPECT_EQ(Starts(), 1);
  counting->Stop(kProcesses);
  EXPECT_TRUE(RunsEnd());
}

TEST_F(DiskCountingTest, UnelevatedNoSessionIsAttempted) {
  record_->elevated = false;
  const auto counting = Make();
  Count(*counting, kProcesses);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kAdministrator); }));
  EXPECT_EQ(Starts(), 0);
}

TEST_F(DiskCountingTest, AFailedStartNamesTheDiskCounters) {
  constexpr std::uint32_t kErrorAccessDenied = 5;
  record_->start_error = Error::Win32(kErrorAccessDenied, L"StartTraceW");
  const auto counting = Make();
  Count(*counting, kProcesses);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kUnavailable); }));
  EXPECT_EQ(log_.Count(L"disk counters unavailable"), 1U);
}

// A transfer event of a layout the decoder does not read ends the session, as a failed consumer
// does: the column and the notice say so instead of showing no activity.
TEST_F(DiskCountingTest, AnUnknownLayoutIsUnavailable) {
  constexpr std::uint16_t kReadId = 10;
  native::EtwEvent event;
  event.provider = etw::kKernelDiskProvider;
  event.id = kReadId;
  event.version = 1;
  const Result<std::optional<etw::DiskEvent>> decoded = etw::DecodeKernelDisk(event);
  ASSERT_FALSE(decoded.has_value());
  const auto counting = Make();
  Count(*counting, kProcesses);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  record_->ended(decoded.error());
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kUnavailable); }));
  EXPECT_EQ(updates_.back().error, decoded.error());
  EXPECT_EQ(log_.Count(L"disk counters unavailable: on this Windows build"), 1U);
  EXPECT_EQ(log_.Count(L"WARN"), 1U);
  EXPECT_TRUE(RunsEnd());
}

// A log line about a task tells which session it is of.
TEST_F(DiskCountingTest, ItsTasksNameTheDiskCounters) {
  record_->elevated_throws = true;
  const auto counting = Make();
  Count(*counting, kProcesses);
  EXPECT_TRUE(DrainUntil([this] { return log_.Count(L"task disk counters start failed") == 1; }));
}

// One second after the transfer a process with its PID is created: the rate that holds the
// transfer is not that process's.
TEST_F(DiskCountingTest, APidUsedAgainStartsAtZero) {
  constexpr std::uint64_t kFileTimePerSecond = 10'000'000;
  const ProcessKey before{.pid = kPid, .create_time = kSystemStart};
  const ProcessKey after{.pid = kPid, .create_time = kSystemStart + (2 * kFileTimePerSecond)};
  const auto counting = Make();
  Count(*counting, kProcesses);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  record_->sink(Read(), kClockStart + kFrequency);
  record_->Advance(4);
  ASSERT_TRUE(DrainUntil([this, before] {
    return updates_.back().table && updates_.back().table->RateOf(before).value_or(0) != 0;
  }));
  EXPECT_EQ(updates_.back().table->RateOf(after), 0U);
}

}  // namespace
}  // namespace qi::services::detail
