// Pools, dedicated threads, the timer, the task wrapper and cancellation.

#include "qi/workers/workers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/native/threads.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "test_util.h"

namespace qi::workers {
namespace {

using std::chrono::milliseconds;
using test_support::RecordingLogSink;
using test_util::WaitFinished;
using test_util::WaitUntil;

// The calling thread's name, read back from the thread list.
[[nodiscard]] std::wstring ThisThreadName() {
  const Result<std::vector<native::ThreadEntry>> threads = native::ListThisProcessThreads();
  if (!threads) {
    return {};
  }
  const auto it = std::ranges::find(*threads, native::CurrentThreadId(), &native::ThreadEntry::id);
  return it == threads->end() ? std::wstring() : it->name;
}

TEST(WorkersTest, RunsTasksOnNamedThreads) {
  RecordingLogSink log;
  Workers workers({}, log);
  std::wstring cpu;
  std::wstring io;
  std::wstring dedicated;
  const OperationHandle a = workers.Submit(
      Pool::kCpu, L"a", [&cpu](const std::stop_token& /*stop*/) { cpu = ThisThreadName(); });
  const OperationHandle b = workers.Submit(
      Pool::kIo, L"b", [&io](const std::stop_token& /*stop*/) { io = ThisThreadName(); });
  const OperationHandle c = workers.Dedicated(
      L"test-loop",
      [&dedicated](const std::stop_token& /*stop*/) { dedicated = ThisThreadName(); });
  ASSERT_TRUE(WaitFinished(a) && WaitFinished(b) && WaitFinished(c));
  EXPECT_EQ(a.status(), OperationStatus::kSucceeded);
  EXPECT_EQ(cpu, L"qi-cpu-1");
  EXPECT_EQ(io, L"qi-io-1");
  EXPECT_EQ(dedicated, L"qi-test-loop");
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_TRUE(test_support::QiThreadsAfter(milliseconds(5000)).empty());
}

TEST(WorkersTest, WrapperRecordsAndLogsAThrownException) {
  RecordingLogSink log;
  Workers workers({.cpu_threads = 1}, log);
  const OperationHandle failing = workers.Submit(
      Pool::kCpu, L"failing",
      [](const std::stop_token& /*stop*/) { throw std::runtime_error("planted failure"); });
  ASSERT_TRUE(WaitFinished(failing));
  EXPECT_EQ(failing.status(), OperationStatus::kFailed);
  EXPECT_EQ(failing.failure(), std::optional<std::wstring>(L"planted failure"));
  EXPECT_EQ(log.Count(L"ERROR task failing failed: planted failure"), 1U);
  // The thread survives and runs the next task.
  const OperationHandle next =
      workers.Submit(Pool::kCpu, L"next", [](const std::stop_token& /*stop*/) {});
  ASSERT_TRUE(WaitFinished(next));
  EXPECT_EQ(next.status(), OperationStatus::kSucceeded);
  workers.Shutdown(Trigger::kRunEnd);
}

TEST(WorkersTest, CancelStopsARunningTaskAndSkipsAQueuedOne) {
  RecordingLogSink log;
  Workers workers({.cpu_threads = 1}, log);
  std::atomic<bool> started{false};
  std::atomic<bool> second_ran{false};
  const OperationHandle first =
      workers.Submit(Pool::kCpu, L"first", [&started](const std::stop_token& stop) {
        started = true;
        while (!stop.stop_requested()) {
          std::this_thread::yield();
        }
      });
  ASSERT_TRUE(WaitUntil([&started] { return started.load(); }));
  const OperationHandle second = workers.Submit(
      Pool::kCpu, L"second", [&second_ran](const std::stop_token& /*stop*/) { second_ran = true; });
  second.Cancel();
  first.Cancel();
  ASSERT_TRUE(WaitFinished(first) && WaitFinished(second));
  EXPECT_EQ(first.status(), OperationStatus::kCanceled);
  EXPECT_EQ(second.status(), OperationStatus::kCanceled);
  EXPECT_FALSE(second_ran.load());
  workers.Shutdown(Trigger::kRunEnd);
}

TEST(WorkersTest, PoolStartsNoMoreThreadsThanItsSize) {
  RecordingLogSink log;
  Workers workers({.cpu_threads = 1, .io_threads = 2}, log);
  constexpr int kTasks = 6;
  std::counting_semaphore<kTasks> release(0);
  std::vector<OperationHandle> operations;
  operations.reserve(kTasks);
  for (int i = 0; i < kTasks; ++i) {
    operations.push_back(workers.Submit(
        Pool::kIo, L"blocked", [&release](const std::stop_token& /*stop*/) { release.acquire(); }));
  }
  ASSERT_TRUE(WaitUntil([&operations] {
    return std::ranges::count(operations, OperationStatus::kRunning, &OperationHandle::status) == 2;
  }));
  const std::vector<std::wstring> names = test_support::QiThreadNames();
  EXPECT_EQ(std::ranges::count_if(
                names, [](const std::wstring& name) { return name.starts_with(L"qi-io-"); }),
            2);
  release.release(kTasks);
  for (const OperationHandle& operation : operations) {
    ASSERT_TRUE(WaitFinished(operation));
    EXPECT_EQ(operation.status(), OperationStatus::kSucceeded);
  }
  workers.Shutdown(Trigger::kRunEnd);
}

// Two submissions back to back with one idle thread: the second starts a second thread instead
// of queuing behind the first.
TEST(WorkersTest, ASecondTaskRunsWhileTheFirstBlocks) {
  RecordingLogSink log;
  Workers workers({.io_threads = 2}, log);
  ASSERT_TRUE(
      WaitFinished(workers.Submit(Pool::kIo, L"warm-up", [](const std::stop_token& /*stop*/) {})));
  std::binary_semaphore release(0);
  const OperationHandle blocked = workers.Submit(
      Pool::kIo, L"blocked", [&release](const std::stop_token& /*stop*/) { release.acquire(); });
  const OperationHandle next =
      workers.Submit(Pool::kIo, L"next", [](const std::stop_token& /*stop*/) {});
  const bool next_finished = WaitFinished(next);
  release.release();
  ASSERT_TRUE(WaitFinished(blocked));
  EXPECT_TRUE(next_finished);
  EXPECT_EQ(next.status(), OperationStatus::kSucceeded);
  workers.Shutdown(Trigger::kRunEnd);
}

TEST(WorkersTest, SubmissionsAfterShutdownAreRefused) {
  RecordingLogSink log;
  Workers workers({}, log);
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_EQ(workers.Submit(Pool::kCpu, L"late", [](const std::stop_token& /*stop*/) {}).status(),
            OperationStatus::kRefused);
  EXPECT_EQ(workers.Dedicated(L"late", [](const std::stop_token& /*stop*/) {}).status(),
            OperationStatus::kRefused);
  EXPECT_FALSE(
      workers.Every(milliseconds(10), Pool::kIo, L"late", [](const std::stop_token& /*stop*/) {})
          .valid());
}

TEST(WorkersTest, TimerSubmitsEveryPeriodUntilCanceled) {
  RecordingLogSink log;
  Workers workers({}, log);
  std::atomic<int> runs{0};
  const TimerHandle timer = workers.Every(milliseconds(5), Pool::kIo, L"tick",
                                          [&runs](const std::stop_token& /*stop*/) { ++runs; });
  ASSERT_TRUE(timer.valid());
  ASSERT_TRUE(WaitUntil([&runs] { return runs.load() >= 3; }));
  timer.Cancel();
  const std::vector<std::wstring> names = test_support::QiThreadNames();
  EXPECT_NE(std::ranges::find(names, L"qi-timer"), names.end());
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_TRUE(test_support::QiThreadsAfter(milliseconds(5000)).empty());
}

}  // namespace
}  // namespace qi::workers
