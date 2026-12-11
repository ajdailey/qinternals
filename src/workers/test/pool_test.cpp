// What a pool does with tasks still queued at the stop, and with a thread that cannot start.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <stdexcept>
#include <stop_token>
#include <thread>

#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"
#include "test_util.h"

namespace qi::workers {
namespace {

using std::chrono::milliseconds;
using test_support::RecordingLogSink;
using test_util::WaitFinished;
using test_util::WaitUntil;

// A Config::before_thread_start that fails the `failing`th thread start, counted from 1.
[[nodiscard]] std::function<void()> FailStart(std::atomic<int>& starts, int failing) {
  return [&starts, failing] {
    if (++starts == failing) {
      throw std::runtime_error("planted thread failure");
    }
  };
}

// Every I/O thread is busy when the two tasks are queued and the shutdown starts: the kRun one runs
// with a token that is not stopped, inside the join, and the other ends canceled.
TEST(PoolTest, AtTheStopAQueuedTaskRunsOnlyWhenItAsksTo) {
  RecordingLogSink log;
  Workers workers({}, log);
  const std::size_t threads = Config{}.io_threads;
  std::atomic<std::size_t> held{0};
  for (std::size_t i = 0; i < threads; ++i) {
    static_cast<void>(workers.Submit(Pool::kIo, L"held", [&held](const std::stop_token& stop) {
      ++held;
      while (!stop.stop_requested()) {
        std::this_thread::yield();
      }
    }));
  }
  ASSERT_TRUE(WaitUntil([&held, threads] { return held.load() == threads; }));
  std::atomic<bool> dropped_ran{false};
  std::atomic<bool> kept_ran{false};
  std::atomic<bool> kept_stopped{true};
  const OperationHandle dropped =
      workers.Submit(Pool::kIo, L"dropped",
                     [&dropped_ran](const std::stop_token& /*stop*/) { dropped_ran = true; });
  const OperationHandle kept = workers.Submit(
      Pool::kIo, L"kept",
      [&kept_ran, &kept_stopped](const std::stop_token& stop) {
        kept_stopped = stop.stop_requested();
        kept_ran = true;
      },
      Priority::kNormal, AtStop::kRun);
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_TRUE(kept_ran.load());
  EXPECT_FALSE(kept_stopped.load());
  EXPECT_EQ(kept.status(), OperationStatus::kSucceeded);
  EXPECT_FALSE(dropped_ran.load());
  EXPECT_EQ(dropped.status(), OperationStatus::kCanceled);
}

// The submission reports the failure, so the task must not run with a later one.
TEST(PoolTest, ATaskWhoseFirstThreadCannotStartNeverRuns) {
  RecordingLogSink log;
  std::atomic<int> starts{0};
  Workers workers({.before_thread_start = FailStart(starts, 1)}, log);
  std::atomic<int> runs{0};
  EXPECT_THROW(static_cast<void>(workers.Submit(
                   Pool::kIo, L"refused", [&runs](const std::stop_token& /*stop*/) { ++runs; })),
               std::runtime_error);
  const OperationHandle next =
      workers.Submit(Pool::kIo, L"next", [](const std::stop_token& /*stop*/) {});
  ASSERT_TRUE(WaitFinished(next));
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_EQ(next.status(), OperationStatus::kSucceeded);
  EXPECT_EQ(runs.load(), 0);
}

// With a pool thread running, a second one that cannot start leaves the task to the first.
TEST(PoolTest, ATaskWhoseSecondThreadCannotStartRunsOnTheFirst) {
  RecordingLogSink log;
  std::atomic<int> starts{0};
  Workers workers({.before_thread_start = FailStart(starts, 2)}, log);
  std::atomic<bool> release{false};
  const OperationHandle first =
      workers.Submit(Pool::kIo, L"first", [&release](const std::stop_token& /*stop*/) {
        while (!release.load()) {
          std::this_thread::yield();
        }
      });
  ASSERT_TRUE(WaitUntil([&first] { return first.status() == OperationStatus::kRunning; }));
  std::atomic<int> runs{0};
  OperationHandle second = first;
  EXPECT_NO_THROW(second = workers.Submit(Pool::kIo, L"second",
                                          [&runs](const std::stop_token& /*stop*/) { ++runs; }));
  release = true;
  ASSERT_TRUE(WaitFinished(first) && WaitFinished(second));
  EXPECT_EQ(starts.load(), 2);
  EXPECT_EQ(log.Count(L"WARN another qi-io thread did not start: planted thread failure"), 1U);
  EXPECT_EQ(runs.load(), 1);
  workers.Shutdown(Trigger::kRunEnd);
}

// A period whose submission throws leaves the next one free to submit.
TEST(PoolTest, AnEveryEntryGoesOnAfterAThreadThatCannotStart) {
  RecordingLogSink log;
  std::atomic<int> starts{0};
  // The first start is the timer's.
  Workers workers({.before_thread_start = FailStart(starts, 2)}, log);
  std::atomic<int> runs{0};
  const TimerHandle timer = workers.Every(milliseconds(5), Pool::kIo, L"tick",
                                          [&runs](const std::stop_token& /*stop*/) { ++runs; });
  ASSERT_TRUE(timer.valid());
  EXPECT_TRUE(WaitUntil([&runs] { return runs.load() >= 3; }));
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_EQ(log.Count(L"ERROR timer entry failed: planted thread failure"), 1U);
}

}  // namespace
}  // namespace qi::workers
