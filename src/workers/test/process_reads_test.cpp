// ProcessReads: a read that does not return is given up and its process rests; others are read.

#include "qi/workers/process_reads.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <stop_token>
#include <tuple>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/native/system_calls.h"
#include "qi/native/threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/terminable.h"
#include "qi/workers/workers.h"

namespace qi::workers {
namespace {

using native::SystemCalls;
using test_support::RecordingLogSink;

constexpr std::chrono::milliseconds kDeadline{50};
constexpr std::uint32_t kErrorTimeout = 1460;    // ERROR_TIMEOUT
constexpr std::uint32_t kErrorCancelled = 1223;  // ERROR_CANCELLED
constexpr ProcessKey kHeld{.pid = 100, .create_time = 1};
constexpr ProcessKey kOther{.pid = 104, .create_time = 2};

class ProcessReadsTest : public ::testing::Test {
 protected:
  void TearDown() override { workers_.Shutdown(Trigger::kRunEnd); }

  // The error of a read of `process` whose system call never returns.
  [[nodiscard]] static std::uint32_t Hold(ProcessReads& reads, const ProcessKey& process) {
    const Result<void> run = reads.Run(process,
                                       [](const SystemCalls& calls) {
                                         std::ignore =
                                             calls.Run([] { native::ParkCurrentThread(); });
                                       },
                                       {});
    return run ? 0 : run.error().code();
  }
  // Whether a read of `process` ran.
  [[nodiscard]] static bool Reads(ProcessReads& reads, const ProcessKey& process) {
    bool ran = false;
    const Result<void> run = reads.Run(
        process, [&ran](const SystemCalls& calls) { ran = calls.Run([] {}).has_value(); }, {});
    return run && ran;
  }
  [[nodiscard]] TerminableWorker& worker() noexcept { return *worker_; }
  [[nodiscard]] Workers& workers() noexcept { return workers_; }

 private:
  RecordingLogSink log_;
  Workers workers_{{}, log_};
  TerminableWorker* worker_ = &workers_.Terminable(L"test-reads", kDeadline);
};

TEST_F(ProcessReadsTest, AProcessThatHeldAReadUpRests) {
  BoundedProcessReads reads(worker());
  EXPECT_EQ(Hold(reads, kHeld), kErrorTimeout);
  EXPECT_FALSE(Reads(reads, kHeld));
  EXPECT_EQ(worker().abandoned(), 1U);
  EXPECT_TRUE(Reads(reads, kOther));
  // A later process with the same ID.
  EXPECT_TRUE(Reads(reads, ProcessKey{.pid = kHeld.pid, .create_time = kHeld.create_time + 1}));
}

TEST_F(ProcessReadsTest, ARestEnds) {
  BoundedProcessReads reads(worker(), std::chrono::seconds(0));
  EXPECT_EQ(Hold(reads, kHeld), kErrorTimeout);
  EXPECT_TRUE(Reads(reads, kHeld));
}

// Past the bound the process whose rest ends first is read again.
TEST_F(ProcessReadsTest, TheRestingProcessesAreLimited) {
  BoundedProcessReads reads(worker(), BoundedProcessReads::kRest, 1);
  EXPECT_EQ(Hold(reads, kHeld), kErrorTimeout);
  EXPECT_EQ(Hold(reads, kOther), kErrorTimeout);
  EXPECT_FALSE(Reads(reads, kOther));
  EXPECT_TRUE(Reads(reads, kHeld));
}

TEST_F(ProcessReadsTest, AStoppedReadIsNotBegun) {
  BoundedProcessReads reads(worker());
  std::stop_source stop;
  stop.request_stop();
  bool ran = false;
  const Result<void> run =
      reads.Run(kOther, [&ran](const SystemCalls& /*calls*/) { ran = true; }, stop.get_token());
  ASSERT_FALSE(run);
  EXPECT_TRUE(WasGivenUp(run.error()));
  EXPECT_FALSE(ran);
}

TEST_F(ProcessReadsTest, AReadAfterTheShutdownFails) {
  BoundedProcessReads reads(worker());
  workers().Shutdown(Trigger::kRunEnd);
  const Result<void> run = reads.Run(kOther, [](const SystemCalls& /*calls*/) {}, {});
  ASSERT_FALSE(run);
  EXPECT_EQ(run.error().code(), kErrorCancelled);
}

}  // namespace
}  // namespace qi::workers
