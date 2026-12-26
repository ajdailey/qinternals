// TerminableWorker: a call ended at the deadline only after it entered its blocking region, the
// replacement thread, and a blocked call at shutdown.

#include "qi/workers/terminable.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <thread>

#include "qi/native/threads.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"
#include "test_util.h"

namespace qi::workers {
namespace {

using std::chrono::milliseconds;
using test_support::HandleCountGuard;
using test_support::RecordingLogSink;

constexpr milliseconds kShortDeadline{50};
// A deadline 40 times shorter than the time a call spends before entering.
constexpr milliseconds kTinyDeadline{5};
constexpr milliseconds kBeforeEntering{200};
// Long enough that the deadline passes only after Shutdown has closed the registry.
constexpr milliseconds kShutdownDeadline{3000};

[[nodiscard]] CallOutcome CallQuick(TerminableWorker& worker) {
  return worker.Call([](InCall& in_call) { in_call.Run([]() noexcept {}); });
}

[[nodiscard]] CallOutcome CallBlocked(TerminableWorker& worker,
                                      std::optional<milliseconds> deadline = std::nullopt) {
  return worker.Call(
      [](InCall& in_call) { in_call.Run([]() noexcept { native::ParkCurrentThread(); }); },
      deadline);
}

TEST(TerminableTest, CompletesACall) {
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-names");
  EXPECT_EQ(CallQuick(worker), CallOutcome::kCompleted);
  EXPECT_EQ(worker.Call([](InCall&) {}), CallOutcome::kCompleted);
  EXPECT_EQ(worker.abandoned(), 0U);
  EXPECT_EQ(worker.threads_started(), 1U);
  workers.Shutdown(Trigger::kRunEnd);
}

TEST(TerminableTest, AbandonsABlockedCallAndReplacesTheThread) {
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-names", kShortDeadline);
  ASSERT_EQ(CallQuick(worker), CallOutcome::kCompleted);
  const HandleCountGuard guard;
  EXPECT_EQ(CallBlocked(worker), CallOutcome::kAbandoned);
  EXPECT_EQ(worker.abandoned(), 1U);
  EXPECT_EQ(worker.threads_started(), 2U);
  EXPECT_EQ(log.Count(L"INFO qi-test-names: call abandoned after 50 ms"), 1U);
  EXPECT_EQ(CallQuick(worker), CallOutcome::kCompleted);
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
  workers.Shutdown(Trigger::kRunEnd);
}

// One call's own deadline: shorter than the worker's, never longer, and not kept for the next call.
TEST(TerminableTest, ACallCanShortenItsDeadlineOnly) {
  constexpr milliseconds kOwn{300};
  constexpr milliseconds kLonger{60'000};
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-names", kOwn);
  EXPECT_EQ(CallBlocked(worker, kShortDeadline), CallOutcome::kAbandoned);
  EXPECT_EQ(log.Count(L"call abandoned after 50 ms"), 1U);
  EXPECT_EQ(CallBlocked(worker), CallOutcome::kAbandoned);
  EXPECT_EQ(CallBlocked(worker, kLonger), CallOutcome::kAbandoned);
  EXPECT_EQ(log.Count(L"call abandoned after 300 ms"), 2U);
  workers.Shutdown(Trigger::kRunEnd);
}

// A call that has not entered its blocking region runs past many deadlines and is not ended:
// a thread in start-up or outside the call can hold the loader or heap lock.
TEST(TerminableTest, NeverEndsAThreadBeforeItEnters) {
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-names", kTinyDeadline);
  const CallOutcome outcome = worker.Call([](InCall& in_call) {
    std::this_thread::sleep_for(kBeforeEntering);
    in_call.Run([]() noexcept {});
  });
  EXPECT_EQ(outcome, CallOutcome::kCompleted);
  EXPECT_EQ(worker.abandoned(), 0U);
  EXPECT_EQ(worker.threads_started(), 1U);
  workers.Shutdown(Trigger::kRunEnd);
}

// The deadline is armed once per call: a second Run does not run and fails the call.
TEST(TerminableTest, ASecondRunInOneCallFailsTheCall) {
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-names");
  bool second_ran = false;
  EXPECT_EQ(worker.Call([&second_ran](InCall& in_call) {
    in_call.Run([]() noexcept {});
    in_call.Run([&second_ran]() noexcept { second_ran = true; });
  }),
            CallOutcome::kFailed);
  EXPECT_FALSE(second_ran);
  EXPECT_EQ(log.Count(L"InCall::Run called twice"), 1U);
  EXPECT_EQ(CallQuick(worker), CallOutcome::kCompleted);
  workers.Shutdown(Trigger::kRunEnd);
}

TEST(TerminableTest, ReportsACallThatThrows) {
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-names");
  EXPECT_EQ(worker.Call([](InCall&) { throw std::runtime_error("planted failure"); }),
            CallOutcome::kFailed);
  EXPECT_EQ(log.Count(L"ERROR qi-test-names: call failed: planted failure"), 1U);
  EXPECT_EQ(CallQuick(worker), CallOutcome::kCompleted);
  workers.Shutdown(Trigger::kRunEnd);
}

// Shutdown with a call blocked in its region: the caller's task ends it at the deadline, no
// replacement starts, and the join completes.
TEST(TerminableTest, ShutdownEndsABlockedCall) {
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-names", kShutdownDeadline);
  std::atomic<bool> entering{false};
  std::atomic<CallOutcome> outcome{CallOutcome::kCompleted};
  workers.Submit(Pool::kIo, L"names",
                 [&worker, &entering, &outcome](const std::stop_token& /*stop*/) {
                   outcome = worker.Call([&entering](InCall& in_call) {
                     entering = true;
                     in_call.Run([]() noexcept { native::ParkCurrentThread(); });
                   });
                 });
  ASSERT_TRUE(test_util::WaitUntil([&entering] { return entering.load(); }));
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_EQ(outcome.load(), CallOutcome::kAbandoned);
  EXPECT_EQ(log.Count(L"no replacement, shutting down"), 1U);
  EXPECT_EQ(log.Count(L"still running"), 0U);
  EXPECT_EQ(CallQuick(worker), CallOutcome::kStopped);
  EXPECT_TRUE(test_support::QiThreadsAfter(milliseconds(5000)).empty());
}

}  // namespace
}  // namespace qi::workers
