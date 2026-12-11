// Workers::DedicatedAbandonable at shutdown: a thread blocked in a call is left running and
// logged at INFO, one whose task throws after the log is gone writes nothing, an idle one stops.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"
#include "test_util.h"

namespace qi::workers {
namespace {

using std::chrono::milliseconds;
using test_support::RecordingLogSink;
using test_util::WaitUntil;

// A DedicatedAbandonable thread blocked in a call that ignores its token: the shutdown waits
// release_bound, logs it at INFO and returns with no WARN; it is the one qi- thread left, until
// the call returns, and then it ends on its own. The gate stays alive through the thread's
// shared_ptr, since the thread can outlive Workers.
TEST(AbandonableTest, AnAbandonableThreadBlockedAtShutdownIsLeftRunning) {
  RecordingLogSink log;
  auto gate = std::make_shared<std::binary_semaphore>(0);
  auto entered = std::make_shared<std::atomic<bool>>(false);
  OperationHandle blocked = [&] {
    Workers workers({}, log);
    OperationHandle handle =
        workers.DedicatedAbandonable(L"test-sid", [gate, entered](const std::stop_token& /*stop*/) {
          entered->store(true);
          gate->acquire();  // Stands for a lookup waiting on a domain controller.
        });
    EXPECT_TRUE(WaitUntil([&entered] { return entered->load(); }));
    const auto start = std::chrono::steady_clock::now();
    workers.Shutdown(Trigger::kRunEnd);
    EXPECT_LT(std::chrono::steady_clock::now() - start, milliseconds(5000));
    return handle;
  }();
  EXPECT_EQ(log.Count(L"INFO shutdown: qi-test-sid still running"), 1U);
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  EXPECT_EQ(test_support::QiThreadNames(), std::vector<std::wstring>{L"qi-test-sid"});
  EXPECT_EQ(blocked.status(), OperationStatus::kRunning);
  gate->release();
  EXPECT_TRUE(WaitUntil([&blocked] { return blocked.status() != OperationStatus::kRunning; }));
  EXPECT_TRUE(test_support::QiThreadsAfter(milliseconds(5000)).empty());
}

// A left thread whose task throws after Workers and the program's LogSink are gone: the failure
// is recorded on the operation and its log line dropped, with no write to the destroyed sink
// (ASan in the asan preset reports one).
TEST(AbandonableTest, AnAbandonedTaskThatThrowsAfterTheLogIsGoneWritesNothing) {
  auto log = std::make_unique<RecordingLogSink>();
  auto gate = std::make_shared<std::binary_semaphore>(0);
  auto entered = std::make_shared<std::atomic<bool>>(false);
  OperationHandle blocked = [&] {
    Workers workers({}, *log);
    OperationHandle handle =
        workers.DedicatedAbandonable(L"test-sid", [gate, entered](const std::stop_token& /*stop*/) {
          entered->store(true);
          gate->acquire();
          throw std::runtime_error("mock failure after shutdown");
        });
    EXPECT_TRUE(WaitUntil([&entered] { return entered->load(); }));
    workers.Shutdown(Trigger::kRunEnd);
    return handle;
  }();
  EXPECT_EQ(log->Count(L"still running"), 1U);
  log.reset();
  gate->release();
  EXPECT_TRUE(WaitUntil([&blocked] { return blocked.status() != OperationStatus::kRunning; }));
  EXPECT_EQ(blocked.status(), OperationStatus::kFailed);
  EXPECT_TRUE(test_support::QiThreadsAfter(milliseconds(5000)).empty());
}

// An idle DedicatedAbandonable thread ends when its token stops after step 5: no INFO, no WARN.
TEST(AbandonableTest, AnIdleAbandonableThreadStopsAfterStepFive) {
  RecordingLogSink log;
  {
    Workers workers({}, log);
    std::atomic<bool> started{false};
    const OperationHandle idle =
        workers.DedicatedAbandonable(L"test-sid", [&started](const std::stop_token& stop) {
          started.store(true);
          while (!stop.stop_requested()) {
            std::this_thread::yield();
          }
        });
    ASSERT_TRUE(WaitUntil([&started] { return started.load(); }));
    workers.Shutdown(Trigger::kRunEnd);
    EXPECT_EQ(idle.status(), OperationStatus::kCanceled);
  }
  EXPECT_EQ(log.Count(L"still running"), 0U);
  EXPECT_TRUE(test_support::QiThreadsAfter(milliseconds(5000)).empty());
}

}  // namespace
}  // namespace qi::workers
