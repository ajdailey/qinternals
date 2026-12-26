// TerminableWorker: a call ended at the deadline only after it entered its blocking region, the
// replacement thread, and a blocked call at shutdown.

#include "qi/workers/terminable.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>

#include "qi/common/expected.h"
#include "qi/native/threads.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/operation.h"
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

// The kernel can write to what the call uses until its thread has ended.
TEST(TerminableTest, WhatAnAbandonedCallWritesToLivesAsLongAsItsThread) {
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-names", kShortDeadline);
  auto written = std::make_shared<int>(0);
  const std::weak_ptr<int> kept = written;
  EXPECT_EQ(
      worker.Call([](InCall& in_call) { in_call.Run([]() noexcept {}); }, std::nullopt, written),
      CallOutcome::kCompleted);
  EXPECT_EQ(kept.use_count(), 1) << "a completed call keeps nothing";
  EXPECT_EQ(
      worker.Call(
          [](InCall& in_call) { in_call.Run([]() noexcept { native::ParkCurrentThread(); }); },
          std::nullopt, std::exchange(written, nullptr)),
      CallOutcome::kAbandoned);
  EXPECT_EQ(kept.expired(), log.Count(L"its thread ends when the system call does") == 0);
  workers.Shutdown(Trigger::kRunEnd);
}

// Each step has the whole deadline: many short ones run past it, and the call is whole.
TEST(TerminableTest, ACallOfManyStepsIsNotEndedBetweenThem) {
  constexpr int kSteps = 40;
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-reads", kShortDeadline);
  int ran = 0;
  EXPECT_EQ(worker.CallSteps(
                [&ran](const Steps& steps) {
                  for (int i = 0; i < kSteps; ++i) {
                    if (steps.Run([] { std::this_thread::sleep_for(milliseconds(2)); })) {
                      ++ran;
                    }
                  }
                },
                {}),
            CallOutcome::kCompleted);
  EXPECT_EQ(ran, kSteps);
  EXPECT_EQ(worker.abandoned(), 0U);
  workers.Shutdown(Trigger::kRunEnd);
}

// The call after an abandoned one can be long before its first step, in a slow thread start-up or a
// lock's wait: its thread is not ended there.
TEST(TerminableTest, ACallAfterAnAbandonedOneIsNotEndedBeforeItsFirstStep) {
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-reads", kShortDeadline);
  EXPECT_EQ(worker.CallSteps(
                [](const Steps& steps) {
                  static_cast<void>(steps.Run([] { native::ParkCurrentThread(); }));
                },
                {}),
            CallOutcome::kAbandoned);
  bool ran = false;
  EXPECT_EQ(worker.CallSteps(
                [&ran](const Steps& steps) {
                  std::this_thread::sleep_for(kBeforeEntering);
                  ran = steps.Run([] {}).has_value();
                },
                {}),
            CallOutcome::kCompleted);
  EXPECT_TRUE(ran);
  EXPECT_EQ(worker.abandoned(), 1U);
  workers.Shutdown(Trigger::kRunEnd);
}

TEST(TerminableTest, CallsAreRefusedOnceTooManyAbandonedThreadsMayRun) {
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-reads", kShortDeadline, 0);
  EXPECT_EQ(CallQuick(worker), CallOutcome::kCompleted);
  EXPECT_EQ(CallBlocked(worker), CallOutcome::kAbandoned);
  EXPECT_EQ(log.Count(L"no replacement, too many of these threads still run"), 1U);
  EXPECT_EQ(CallQuick(worker), CallOutcome::kRefused);
  EXPECT_EQ(worker.CallSteps([](const Steps& /*steps*/) {}, {}), CallOutcome::kRefused);
  EXPECT_EQ(worker.threads_started(), 1U);
  workers.Shutdown(Trigger::kRunEnd);
}

// A stop ends the wait for the call before, which can take long.
TEST(TerminableTest, AStopEndsTheWaitForABusyWorker) {
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-reads");
  std::atomic<bool> running{false};
  std::atomic<bool> release{false};
  const OperationHandle first =
      workers.Submit(Pool::kIo, L"first", [&](const std::stop_token& /*stop*/) {
        static_cast<void>(worker.CallSteps(
            [&](const Steps& /*steps*/) {
              running = true;
              release.wait(false);
            },
            {}));
      });
  ASSERT_TRUE(test_util::WaitUntil([&running] { return running.load(); }));
  std::stop_source stop;
  std::atomic<bool> waited{false};
  std::atomic<CallOutcome> outcome{CallOutcome::kCompleted};
  const OperationHandle second =
      workers.Submit(Pool::kIo, L"second", [&](const std::stop_token& /*stop*/) {
        waited = true;
        outcome = worker.CallSteps([](const Steps& /*steps*/) {}, stop.get_token());
      });
  EXPECT_TRUE(test_util::WaitUntil([&waited] { return waited.load(); }));
  stop.request_stop();
  EXPECT_TRUE(test_util::WaitFinished(second)) << "the first call still runs";
  EXPECT_EQ(outcome.load(), CallOutcome::kStopped);
  release = true;
  release.notify_all();
  EXPECT_TRUE(test_util::WaitFinished(first));
  workers.Shutdown(Trigger::kRunEnd);
}

// A thread that is still in the kernel writes to it after the worker is gone.
TEST(TerminableTest, WhatAThreadStillWritesToOutlivesTheWorker) {
  auto written = std::make_shared<int>(0);
  const std::weak_ptr<int> kept = written;
  RecordingLogSink log;
  {
    Workers workers({}, log);
    TerminableWorker& worker = workers.Terminable(L"test-names", kShortDeadline);
    EXPECT_EQ(
        worker.Call(
            [](InCall& in_call) { in_call.Run([]() noexcept { native::ParkCurrentThread(); }); },
            std::nullopt, std::exchange(written, nullptr)),
        CallOutcome::kAbandoned);
    workers.Shutdown(Trigger::kRunEnd);
  }
  if (log.Count(L"its thread ends when the system call does") != 0) {
    EXPECT_FALSE(kept.expired());
  }
}

TEST(TerminableTest, AStepThatDoesNotReturnAbandonsTheCall) {
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-reads", kShortDeadline);
  std::atomic<int> after{0};
  EXPECT_EQ(worker.CallSteps(
                [&after](const Steps& steps) {
                  static_cast<void>(steps.Run([] {}));
                  static_cast<void>(steps.Run([] { native::ParkCurrentThread(); }));
                  ++after;
                },
                {}),
            CallOutcome::kAbandoned);
  EXPECT_EQ(after.load(), 0);
  EXPECT_EQ(log.Count(L"INFO qi-test-reads: call abandoned after 50 ms"), 1U);
  EXPECT_EQ(CallQuick(worker), CallOutcome::kCompleted);
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_EQ(log.Count(L"still running"), 0U);
}

// The call itself ends: what it did until then is whole.
TEST(TerminableTest, NoStepRunsOnceTheCallIsStoppedOrItsTimeIsSpent) {
  constexpr milliseconds kStep{3};
  constexpr milliseconds kMost{2};
  RecordingLogSink log;
  Workers workers({}, log);
  TerminableWorker& worker = workers.Terminable(L"test-reads");
  std::stop_source stop;
  stop.request_stop();
  std::uint32_t stopped = 0;
  EXPECT_EQ(worker.CallSteps(
                [&stopped](const Steps& steps) {
                  if (const Result<void> run = steps.Run([] {}); !run) {
                    stopped = run.error().code();
                  }
                },
                stop.get_token()),
            CallOutcome::kCompleted);
  EXPECT_EQ(stopped, 1223U);  // ERROR_CANCELLED
  std::uint32_t spent = 0;
  EXPECT_EQ(worker.CallSteps(
                [&](const Steps& steps) {
                  EXPECT_TRUE(steps.Run([&] { std::this_thread::sleep_for(kStep); }));
                  if (const Result<void> run = steps.Run([] {}); !run) {
                    spent = run.error().code();
                  }
                },
                {}, kMost),
            CallOutcome::kCompleted);
  EXPECT_EQ(spent, 1460U);  // ERROR_TIMEOUT
  workers.Shutdown(Trigger::kRunEnd);
}

}  // namespace
}  // namespace qi::workers
