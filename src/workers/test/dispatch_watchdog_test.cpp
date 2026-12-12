// DispatchWatchdog over a ManualDispatcher the test thread drains: a probe left queued past the
// threshold is one stall, logged with the test thread's stack (the unavailable text under
// emulation), and its delay is logged when it runs; a dispatcher drained in time logs nothing.

#include "qi/workers/dispatch_watchdog.h"

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <thread>

#include "qi/native/threads.h"
#include "qi/test_support/emulation.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::workers {
namespace {

using std::chrono::milliseconds;
using test_support::ManualDispatcher;
using test_support::RecordingLogSink;

constexpr milliseconds kBound{30000};
constexpr milliseconds kPoll{5};
constexpr milliseconds kThreePeriods{150};
constexpr int kProbes = 5;

TEST(DispatchWatchdogTest, AQueuedProbeIsOneStallWithTheStackAndItsDelay) {
  RecordingLogSink log;
  ManualDispatcher dispatcher;
  Workers workers({}, log);
  const DispatchWatchdog watchdog(workers, dispatcher, log, native::CurrentThreadId(),
                                  {.period = milliseconds(50), .threshold = milliseconds(20)});
  ASSERT_TRUE(dispatcher.WaitForPost(kBound));
  // The probe stays queued until the watchdog reports it; the WARN line, with the stack, is
  // written after the count rises.
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (log.Count(L"dispatch stalled") == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  ASSERT_EQ(watchdog.stalls(), 1U);
  // Three more periods with the probe still queued: no second probe, no second report.
  std::this_thread::sleep_for(kThreePeriods);
  EXPECT_EQ(watchdog.stalls(), 1U);
  EXPECT_EQ(log.Count(L"dispatch stalled"), 1U);
  if (test_support::RunsEmulated()) {
    EXPECT_EQ(log.Count(L"stack capture unavailable under emulation; use the ARM64 build"), 1U);
    EXPECT_EQ(log.Count(L"+0x"), 0U);
  } else {
    EXPECT_EQ(log.Count(L".dll+0x"), 1U) << "the stack names module offsets";
  }
  EXPECT_EQ(dispatcher.Drain(), 1U);
  EXPECT_EQ(log.Count(L"dispatch delayed"), 1U);
  workers.Shutdown(Trigger::kRunEnd);
}

TEST(DispatchWatchdogTest, ADispatcherDrainedInTimeLogsNothing) {
  RecordingLogSink log;
  ManualDispatcher dispatcher;
  Workers workers({}, log);
  // Probes at the period; a threshold far above a prompt drain and below the wait bound.
  const DispatchWatchdog watchdog(workers, dispatcher, log, native::CurrentThreadId(),
                                  {.period = milliseconds(500), .threshold = milliseconds(250)});
  for (int probe = 0; probe < kProbes; ++probe) {
    ASSERT_TRUE(dispatcher.WaitForPost(kBound));
    EXPECT_EQ(dispatcher.Drain(), 1U);
  }
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_EQ(watchdog.stalls(), 0U);
  EXPECT_EQ(log.Count(L"dispatch"), 0U);
}

}  // namespace
}  // namespace qi::workers
