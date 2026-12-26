// CaptureSessions' stops over a fake backend: consumers that outlive the sessions' stop share one
// deadline, and every later Stop returns that same result; a stop right after the start waits for
// the consumers to attach, whatever the start still had to do when it was called; the consumer wait
// runs outside the session lock (a Start, a second Stop and the shutdown's stop during it); a
// failed start with a live consumer, and a trace the shutdown closed, read as not drained; the
// losses come from the stop itself, are reported by the user's stop only and are kept; and a
// session that fails to stop is stopped by name.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "fake_capture_backend.h"
#include "qi/capture/capture_sessions.h"
#include "qi/capture/capture_specs.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/test_support/qi_threads.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

using test::ConsumerThreadsAfter;
using test::CountOf;
using test::FakeBackend;
using test::FakeSource;
using test::kBound;
using test::kErrorBadLength;
using test::kErrorBusy;
using test::kErrorInvalidParameter;
using test::kHeld;
using test::SmallOptions;
using test::StopResult;

// A stop bound the test lets pass: longer than a loaded host delays the test thread.
constexpr std::chrono::seconds kShortWait{3};
constexpr std::uint32_t kErrorNotRunning = 4201;  // ERROR_WMI_INSTANCE_NOT_FOUND

// Bounds only a defect reaches.
[[nodiscard]] CaptureOptions PatientOptions() {
  CaptureOptions options = SmallOptions();
  options.stop_bound = kHeld;
  options.attach_bound = kHeld;
  return options;
}

class CaptureStopTest : public test::CaptureFixture {
 public:
  // Polls until one Stop waits for another's result or for the consumers to attach, or kBound
  // passes.
  [[nodiscard]] static bool AStopWaits(const CaptureSessions& sessions) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (sessions.waiting_stops() != 1 && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    return sessions.waiting_stops() == 1;
  }
  void StartOnAWorker(CaptureSessions& sessions, const std::shared_ptr<StopResult>& started) {
    static_cast<void>(workers_.Submit(
        workers::Pool::kIo, L"capture start",
        [&sessions, started](const std::stop_token& /*stop*/) {
          started->Set(sessions.Start(PatientOptions(), std::stop_token()).has_value());
        }));
  }
};

// Two consumers that outlive their sessions' stop share one deadline, then their traces close. A
// later Stop returns the same result.
TEST_F(CaptureStopTest, ConsumersThatOutliveTheStopShareOneDeadline) {
  CaptureSessions sessions(workers_, log_, OutlivingBackend());
  CaptureOptions options = SmallOptions();
  options.stop_bound = kShortWait;
  ASSERT_TRUE(sessions.Start(options, std::stop_token()).has_value());
  const auto before = std::chrono::steady_clock::now();
  EXPECT_FALSE(sessions.Stop());
  const auto took = std::chrono::steady_clock::now() - before;
  EXPECT_GE(took, options.stop_bound * 9 / 10);
  EXPECT_LT(took, options.stop_bound * 9 / 5) << "one deadline for both, not one each";
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  EXPECT_FALSE(sessions.Stop()) << "the last stop's result, not the state's";
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
}

// A failed start closes the trace of a consumer still running: no channel is final.
TEST_F(CaptureStopTest, AStopAfterAFailedStartWithALiveConsumerIsNotDrained) {
  std::unique_ptr<FakeBackend> backend = OutlivingBackend();
  backend->faults.enable = Error::Win32(kErrorBadLength, L"EnableTraceEx2");
  CaptureSessions sessions(workers_, log_, std::move(backend));
  const Result<void> started = sessions.Start(SmallOptions(), std::stop_token());
  ASSERT_FALSE(started.has_value());
  EXPECT_EQ(started.error().code(), kErrorBadLength);
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  EXPECT_FALSE(sessions.Stop());
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
}

// The consumer wait runs without the session lock: a Start and a loss poll return while the
// consumers are still held.
TEST_F(CaptureStopTest, AStartDuringTheConsumerWaitFailsAtOnce) {
  std::unique_ptr<FakeBackend> backend = OutlivingBackend();
  const std::shared_ptr<FakeSource> manifest = backend->manifest_source;
  const std::shared_ptr<FakeSource> kernel = backend->kernel_source;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  auto stopped = std::make_shared<StopResult>();
  StopIntoTheWait(sessions, stopped);
  const Result<void> started = sessions.Start(SmallOptions(), std::stop_token());
  static_cast<void>(sessions.PollLosses());
  EXPECT_EQ(sessions.state(), CaptureState::kStopping) << "both returned during the wait";
  ASSERT_FALSE(started.has_value());
  EXPECT_EQ(started.error().code(), kErrorBusy);
  manifest->Drain();
  kernel->Drain();
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(true));
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  EXPECT_TRUE(ConsumerThreadsAfter().empty());
}

// A Stop during another's consumer wait runs no second sequence and returns the first's result.
TEST_F(CaptureStopTest, TwoConcurrentStopsRunOneSequence) {
  CaptureSessions sessions(workers_, log_, OutlivingBackend());
  auto stopped = std::make_shared<StopResult>();
  StopIntoTheWait(sessions, stopped, kShortWait);
  EXPECT_FALSE(sessions.Stop()) << "the first stop's result: its consumers outlived the deadline";
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  const std::vector<std::wstring> calls = calls_->Taken();
  for (const wchar_t* call : {L"stop capture", L"stop kernel", L"close capture", L"close kernel"}) {
    EXPECT_EQ(CountOf(calls, call), 1U) << call;
  }
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(false));
  EXPECT_TRUE(ConsumerThreadsAfter().empty());
}

// Two Stops whose consumers drain both return true.
TEST_F(CaptureStopTest, AJoinedStopReturnsTheFirstOnesSuccess) {
  std::unique_ptr<FakeBackend> backend = OutlivingBackend();
  const std::shared_ptr<FakeSource> manifest = backend->manifest_source;
  const std::shared_ptr<FakeSource> kernel = backend->kernel_source;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  auto first = std::make_shared<StopResult>();
  StopIntoTheWait(sessions, first);
  auto second = std::make_shared<StopResult>();
  StopOnAWorker(sessions, second);
  EXPECT_TRUE(AStopWaits(sessions)) << "the second Stop joined the first";
  manifest->Drain();
  kernel->Drain();
  EXPECT_EQ(first->Wait(), std::optional<bool>(true));
  EXPECT_EQ(second->Wait(), std::optional<bool>(true));
  EXPECT_EQ(CountOf(calls_->Taken(), L"stop capture"), 1U);
}

// The shutdown's stop, here the destructor's, during a Stop's consumer wait finds the lock free:
// it stops both sessions by name while the consumers are still held, with no WARN, and the Stop
// closes its traces when its wait ends.
TEST_F(CaptureStopTest, TheShutdownStopDuringTheConsumerWaitStopsByNameAtOnce) {
  std::unique_ptr<FakeBackend> backend = OutlivingBackend();
  const std::shared_ptr<FakeSource> manifest = backend->manifest_source;
  const std::shared_ptr<FakeSource> kernel = backend->kernel_source;
  auto sessions = std::make_unique<CaptureSessions>(workers_, log_, std::move(backend));
  auto stopped = std::make_shared<StopResult>();
  StopIntoTheWait(*sessions, stopped);
  sessions.reset();
  const std::vector<std::wstring> calls = calls_->Taken();
  EXPECT_EQ(CountOf(calls, L"stop by name capture"), 1U);
  EXPECT_EQ(CountOf(calls, L"stop by name kernel"), 1U);
  EXPECT_EQ(CountOf(calls, L"close capture"), 0U) << "the Stop closes its traces";
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
  manifest->Drain();
  kernel->Drain();
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(true));
  EXPECT_EQ(CountOf(calls_->Taken(), L"close capture"), 1U);
  EXPECT_TRUE(ConsumerThreadsAfter().empty());
}

// Shutdown step 2 closes both traces, so the events still queued are dropped: a Stop in its
// consumer wait and one after the shutdown read as not drained.
TEST_F(CaptureStopTest, AStopWhoseTracesTheShutdownClosedIsNotDrained) {
  CaptureSessions sessions(workers_, log_, OutlivingBackend());
  auto stopped = std::make_shared<StopResult>();
  StopIntoTheWait(sessions, stopped);
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(false));
  EXPECT_FALSE(sessions.Stop());
}

TEST_F(CaptureStopTest, AStopAfterTheShutdownIsNotDrained) {
  CaptureSessions sessions(workers_, log_, Backend());
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_FALSE(sessions.Stop());
}

// Shutdown step 4 stops a running capture without the loss report; the user's Stop reports.
TEST_F(CaptureStopTest, TheShutdownStopReportsNoLosses) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->faults = {.lost = 3, .lost_at_stop = 3, .stop = {}, .enable = {}};
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  EXPECT_EQ(CountOf(calls_->Taken(), L"stop kernel"), 1U);
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
}

// The report and the counts kept come from the stop: they hold what was lost after the last query.
TEST_F(CaptureStopTest, TheUsersStopReportsTheLossesTheStopReturns) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->faults.lost_at_stop = 3;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  EXPECT_EQ(sessions.PollLosses().events_lost, 0U);
  EXPECT_TRUE(sessions.Stop());
  EXPECT_EQ(log_.Count(L"events lost by the sessions: 6 events"), 1U);
  EXPECT_EQ(sessions.PollLosses().events_lost, 6U) << "kept until the next start";
  std::stop_source canceled;
  canceled.request_stop();
  EXPECT_FALSE(sessions.Start(SmallOptions(), canceled.get_token()).has_value());
  EXPECT_EQ(sessions.PollLosses().events_lost, 0U) << "dropped by a start that ran no session";
}

// A stop that fails is made again by name, by the session itself, with a WARN, and the last losses
// polled stand.
TEST_F(CaptureStopTest, ASessionThatFailsToStopIsStoppedByName) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->faults.lost = 2;
  backend->faults.stop = Error::Win32(kErrorBadLength, L"ControlTraceW");
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  EXPECT_EQ(sessions.PollLosses().events_lost, 4U);
  EXPECT_TRUE(sessions.Stop());
  const std::vector<std::wstring> calls = calls_->Taken();
  EXPECT_EQ(CountOf(calls, L"session stop by name capture"), 1U);
  EXPECT_EQ(CountOf(calls, L"session stop by name kernel"), 1U);
  EXPECT_EQ(log_.Count(L"; stop by name: done"), 2U);
  EXPECT_EQ(sessions.PollLosses().events_lost, 4U);
}

// A session something else stopped needs no second stop.
TEST_F(CaptureStopTest, ASessionThatNoLongerRunsIsNotStoppedByName) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->faults.stop = Error::Win32(kErrorNotRunning, L"ControlTraceW");
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  EXPECT_TRUE(sessions.Stop());
  EXPECT_EQ(CountOf(calls_->Taken(), L"session stop by name capture"), 0U);
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
}

// A session stopped while ProcessTrace attaches to it loses what it holds: the stop waits first.
TEST_F(CaptureStopTest, AStopRightAfterTheStartWaitsForTheConsumersToAttach) {
  std::unique_ptr<FakeBackend> backend = Backend();
  const std::shared_ptr<FakeSource> kernel = backend->kernel_source;
  kernel->HoldProcess();
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(PatientOptions(), std::stop_token()).has_value());
  auto stopped = std::make_shared<StopResult>();
  StopOnAWorker(sessions, stopped);
  EXPECT_TRUE(AStopWaits(sessions));
  kernel->ReleaseProcess();
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(true));
  const std::vector<std::wstring> calls = calls_->Taken();
  const auto at = [&calls](const wchar_t* call) { return std::ranges::find(calls, call); };
  ASSERT_NE(at(L"stop capture"), calls.end());
  EXPECT_LT(at(L"deliver kernel"), at(L"stop capture"));
  EXPECT_FALSE(sessions.drain_error().has_value());
}

// The stop is called while the start holds the session lock, and gets it once the capture runs.
TEST_F(CaptureStopTest, AStopDuringTheSessionCallsWaitsForTheConsumersToAttach) {
  std::unique_ptr<FakeBackend> backend = Backend();
  const std::shared_ptr<FakeSource> kernel = backend->kernel_source;
  kernel->HoldProcess();
  test::SnapshotGate gate;
  backend->at_kernel_start = [&gate] { gate.Pass(); };
  CaptureSessions sessions(workers_, log_, std::move(backend));
  auto started = std::make_shared<StopResult>();
  StartOnAWorker(sessions, started);
  ASSERT_TRUE(gate.Entered(1));
  auto stopped = std::make_shared<StopResult>();
  StopOnAWorker(sessions, stopped);
  gate.Release();
  EXPECT_EQ(started->Wait(), std::optional<bool>(true));
  EXPECT_TRUE(AStopWaits(sessions));
  EXPECT_EQ(CountOf(calls_->Taken(), L"stop kernel"), 0U);
  kernel->ReleaseProcess();
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(true));
}

// Past the attach bound the stop goes on, and the consumer's error says what was lost.
TEST_F(CaptureStopTest, AConsumerThatNeverAttachedIsNotDrained) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->kernel_source->HoldProcess();
  CaptureSessions sessions(workers_, log_, std::move(backend));
  CaptureOptions options = PatientOptions();
  options.attach_bound = kDefaultAttachBound;
  ASSERT_TRUE(sessions.Start(options, std::stop_token()).has_value());
  auto stopped = std::make_shared<StopResult>();
  StopOnAWorker(sessions, stopped);
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(false)) << "before half of the stop bound";
  EXPECT_EQ(sessions.drain_error().transform([](const Error& error) { return error.code(); }),
            std::optional<std::uint32_t>(kErrorInvalidParameter));
}

TEST_F(CaptureStopTest, AConsumerThatEndedIsNotWaitedFor) {
  std::unique_ptr<FakeBackend> backend = Backend();
  const std::shared_ptr<FakeSource> kernel = backend->kernel_source;
  kernel->HoldProcess();
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(PatientOptions(), std::stop_token()).has_value());
  auto stopped = std::make_shared<StopResult>();
  StopOnAWorker(sessions, stopped);
  EXPECT_TRUE(AStopWaits(sessions));
  kernel->End(Error::Win32(kErrorBadLength, L"ProcessTrace"));
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(false));
}

// A trace that fails during the drain lost its last buffers: not drained, and the error is kept
// until the next start.
TEST_F(CaptureStopTest, AConsumerThatFailsDuringTheDrainIsNotDrained) {
  std::unique_ptr<FakeBackend> backend = OutlivingBackend();
  const std::shared_ptr<FakeSource> manifest = backend->manifest_source;
  const std::shared_ptr<FakeSource> kernel = backend->kernel_source;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  auto stopped = std::make_shared<StopResult>();
  StopIntoTheWait(sessions, stopped);
  EXPECT_FALSE(sessions.drain_error().has_value());
  manifest->Drain();
  kernel->End(Error::Win32(kErrorBadLength, L"ProcessTrace"));
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(false));
  EXPECT_FALSE(sessions.Stop()) << "the last stop's result";
  EXPECT_FALSE(sessions.ended().has_value()) << "the end came after the stop began";
  EXPECT_EQ(sessions.drain_error().transform([](const Error& error) { return error.code(); }),
            std::optional<std::uint32_t>(kErrorBadLength));
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  EXPECT_FALSE(sessions.drain_error().has_value());
  manifest->Drain();
  kernel->Drain();
  EXPECT_TRUE(sessions.Stop());
}

}  // namespace
}  // namespace qi::capture
