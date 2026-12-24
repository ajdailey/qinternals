// CaptureSessions' starts over a fake backend: the sequence and its order, the open-handle snapshot
// outside the session lock (a Stop during it returns at once and cancels the start, a second start
// owns the state also while its own snapshot runs, a quit starts no session), an unelevated start,
// a failed second session, a start that is refused while running, and a consumer that ends (the
// state reads kEnded, never kRunning).

#include "qi/capture/capture_sessions.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "fake_capture_backend.h"
#include "qi/capture/open_objects.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/native/etw_calls.h"
#include "qi/test_support/qi_threads.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

using test::CountOf;
using test::FakeBackend;
using test::FakeSource;
using test::kBound;
using test::kErrorBadLength;
using test::kErrorCancelled;
using test::kErrorElevation;
using test::kErrorInvalidState;
using test::SmallOptions;
using test::SnapshotGate;
using test::StateBecomes;
using test::StopResult;
using test::ThreadsBecome;

// A Start's error code, 0 for success, set on a worker.
class StartResult {
 public:
  void Set(std::uint32_t code) {
    const std::scoped_lock lock(mutex_);
    code_ = code;
    changed_.notify_all();
  }
  // The code once set, or nullopt when kBound passes first.
  [[nodiscard]] std::optional<std::uint32_t> Wait() {
    std::unique_lock lock(mutex_);
    changed_.wait_for(lock, kBound, [this] { return code_.has_value(); });
    return code_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  std::optional<std::uint32_t> code_;
};

class CaptureSessionsTest : public test::CaptureFixture {
 public:
  // Starts a capture on a worker, with `own` as its stop token; its result comes in the returned
  // slot.
  [[nodiscard]] std::shared_ptr<StartResult> StartOnAWorker(CaptureSessions& sessions,
                                                            const std::stop_token& own = {}) {
    auto result = std::make_shared<StartResult>();
    static_cast<void>(workers_.Submit(workers::Pool::kIo, L"capture start",
                                      [&sessions, result, own](const std::stop_token& /*stop*/) {
                                        const Result<void> started =
                                            sessions.Start(SmallOptions(), own);
                                        result->Set(started ? 0U : started.error().code());
                                      }));
    return result;
  }
  // Polls until the backend's first snapshot began, or kBound passes.
  [[nodiscard]] static bool SnapshotBegins(const std::atomic<bool>& reading) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (!reading.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    return reading.load();
  }
};

TEST_F(CaptureSessionsTest, StartRunsTheSequenceInOrderAndStopUndoesIt) {
  CaptureSessions sessions(workers_, log_, Backend());
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  EXPECT_EQ(sessions.state(), CaptureState::kRunning);
  const std::vector<std::wstring> started = calls_->Taken();
  EXPECT_EQ(started,
            (std::vector<std::wstring>{L"open objects", L"start capture", L"start kernel",
                                       L"open capture", L"open kernel", L"enable capture"}));
  EXPECT_EQ(ThreadsBecome({L"qi-etw-kernel", L"qi-etw-manifest"}),
            (std::vector<std::wstring>{L"qi-etw-kernel", L"qi-etw-manifest"}));
  ASSERT_NE(sessions.open_objects(), nullptr);
  EXPECT_EQ(sessions.open_objects()->files.size(), 1U);
  EXPECT_NE(sessions.manifest_channel(), nullptr);
  EXPECT_NE(sessions.kernel_channel(), nullptr);
  EXPECT_FALSE(sessions.Start(SmallOptions(), std::stop_token()).has_value());

  EXPECT_TRUE(sessions.Stop());
  EXPECT_TRUE(sessions.Stop());
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  const std::vector<std::wstring> all = calls_->Taken();
  const std::vector<std::wstring> stopped(all.begin() + static_cast<std::ptrdiff_t>(started.size()),
                                          all.end());
  // The sessions stop first, so each consumer drains its last buffers; then the traces close.
  EXPECT_EQ(stopped, (std::vector<std::wstring>{L"stop capture", L"stop kernel", L"close capture",
                                                L"close kernel"}));
  EXPECT_FALSE(sessions.ended().has_value()) << "the stop's own end is not kept";
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
}

// The snapshot runs without the session lock: a Stop during it returns at once, the snapshot still
// held, and the start then ends canceled with no session started.
TEST_F(CaptureSessionsTest, AStopDuringTheSnapshotReturnsAtOnceAndCancelsTheStart) {
  std::unique_ptr<FakeBackend> backend = Backend();
  auto gate = std::make_shared<SnapshotGate>();
  backend->gate = gate;
  const std::shared_ptr<std::atomic<bool>> reading = backend->reading;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  const std::shared_ptr<StartResult> started = StartOnAWorker(sessions);
  EXPECT_TRUE(SnapshotBegins(*reading));
  auto stopped = std::make_shared<StopResult>();
  StopOnAWorker(sessions, stopped);
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(true)) << "no consumer ran";
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  gate->Release();
  EXPECT_EQ(started->Wait(), std::optional<std::uint32_t>(kErrorCancelled));
  EXPECT_EQ(calls_->Taken(), std::vector<std::wstring>{L"open objects"});
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
}

// A Stop asks the snapshot itself to end. The start's own token ends it when the Stop did not.
TEST_F(CaptureSessionsTest, AStopDuringTheSnapshotRequestsItsStop) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->wait_for_stop = true;
  const std::shared_ptr<std::atomic<bool>> reading = backend->reading;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  std::stop_source own;
  const std::shared_ptr<StartResult> started = StartOnAWorker(sessions, own.get_token());
  EXPECT_TRUE(SnapshotBegins(*reading));
  auto stopped = std::make_shared<StopResult>();
  StopOnAWorker(sessions, stopped);
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(true));
  EXPECT_EQ(started->Wait(), std::optional<std::uint32_t>(kErrorCancelled));
  own.request_stop();
  EXPECT_TRUE(started->Wait().has_value());
  EXPECT_TRUE(stopped->Wait().has_value());
}

// A start whose snapshot outlives a Stop and a second start leaves the second's capture alone.
TEST_F(CaptureSessionsTest, AStartWhoseSnapshotOutlivesASecondStartEndsCanceled) {
  std::unique_ptr<FakeBackend> backend = Backend();
  auto gate = std::make_shared<SnapshotGate>();
  backend->gate = gate;
  const std::shared_ptr<std::atomic<bool>> reading = backend->reading;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  const std::shared_ptr<StartResult> first = StartOnAWorker(sessions);
  EXPECT_TRUE(SnapshotBegins(*reading));
  auto stopped = std::make_shared<StopResult>();
  StopOnAWorker(sessions, stopped);
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(true));
  const std::shared_ptr<StartResult> second = StartOnAWorker(sessions);
  EXPECT_EQ(second->Wait(), std::optional<std::uint32_t>(0));
  gate->Release();
  EXPECT_EQ(first->Wait(), std::optional<std::uint32_t>(kErrorCancelled));
  EXPECT_EQ(sessions.state(), CaptureState::kRunning);
  EXPECT_EQ(CountOf(calls_->Taken(), L"start capture"), 1U);
  EXPECT_TRUE(sessions.Stop());
}

// The first start's snapshot ends while the second start is in its own: the state is kStarting, and
// only the generation tells the first that it is not its own.
TEST_F(CaptureSessionsTest, AStartWhoseSnapshotEndsDuringTheNextOnesLeavesTheStateAlone) {
  std::unique_ptr<FakeBackend> backend = Backend();
  auto gate = std::make_shared<SnapshotGate>(2);
  backend->gate = gate;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  const std::shared_ptr<StartResult> first = StartOnAWorker(sessions);
  EXPECT_TRUE(gate->Entered(1));
  auto stopped = std::make_shared<StopResult>();
  StopOnAWorker(sessions, stopped);
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(true));
  const std::shared_ptr<StartResult> second = StartOnAWorker(sessions);
  EXPECT_TRUE(gate->Entered(2));
  gate->Release(1);
  EXPECT_EQ(first->Wait(), std::optional<std::uint32_t>(kErrorCancelled));
  EXPECT_EQ(CountOf(calls_->Taken(), L"start capture"), 0U);
  EXPECT_EQ(sessions.state(), CaptureState::kStarting) << "the second start's";
  gate->Release(2);
  EXPECT_EQ(second->Wait(), std::optional<std::uint32_t>(0));
  EXPECT_EQ(sessions.state(), CaptureState::kRunning);
  EXPECT_TRUE(sessions.Stop());
}

TEST_F(CaptureSessionsTest, AQuitDuringTheOpenHandleSnapshotStartsNoSession) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->wait_for_stop = true;
  const std::shared_ptr<std::atomic<bool>> reading = backend->reading;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  auto result = std::make_shared<std::optional<Result<void>>>();
  static_cast<void>(workers_.Submit(workers::Pool::kIo, L"capture start",
                                    [&sessions, result](const std::stop_token& stop) {
                                      *result = sessions.Start(SmallOptions(), stop);
                                    }));
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (!reading->load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  ASSERT_TRUE(reading->load());
  workers_.Shutdown(workers::Trigger::kWindowClose);
  const Result<void> outcome =
      result->value_or(Result<void>(std::unexpected(Error::Win32(0, L"no result"))));
  ASSERT_FALSE(outcome.has_value());
  EXPECT_EQ(outcome.error().code(), kErrorCancelled);
  EXPECT_EQ(calls_->Taken(), std::vector<std::wstring>{L"open objects"});
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  EXPECT_EQ(log_.Count(L"stop by name"), 0U);
}

TEST_F(CaptureSessionsTest, AFlushThatFailsWarnsOncePerCaptureAndNeedsARunningOne) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->faults.flush = Error::Win32(test::kErrorBadLength, L"ControlTraceW(flush)");
  CaptureSessions sessions(workers_, log_, std::move(backend));
  EXPECT_FALSE(sessions.TryFlush());
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  EXPECT_TRUE(sessions.TryFlush());
  EXPECT_TRUE(sessions.TryFlush());
  EXPECT_EQ(test::CountOf(calls_->Taken(), L"flush capture"), 2U);
  EXPECT_EQ(test::CountOf(calls_->Taken(), L"flush kernel"), 2U)
      << "a session that fails to flush does not keep the other from it";
  EXPECT_EQ(log_.Count(L"WARN"), 1U);
  EXPECT_TRUE(sessions.Stop());
  EXPECT_FALSE(sessions.TryFlush());
}

TEST_F(CaptureSessionsTest, ARefusedStackFilterWarnsOnceAndTheCaptureRuns) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->faults.refused = Error::Win32(test::kErrorBadLength, L"EnableTraceEx2(capture)");
  CaptureSessions sessions(workers_, log_, std::move(backend));
  for (int start = 0; start < 2; ++start) {
    ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
    EXPECT_EQ(sessions.state(), CaptureState::kRunning);
    EXPECT_TRUE(sessions.Stop());
  }
  EXPECT_EQ(log_.Count(L"WARN"), 1U);
  EXPECT_EQ(log_.Count(L"stack filter"), 1U);
}

// A kernel event kind without a built-in layout warns once, however many of its events come.
TEST_F(CaptureSessionsTest, AKernelLayoutAskedOfWindowsWarnsOnce) {
  constexpr std::uint8_t kUnknownVersion = 0xEE;
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->kernel_source->DeliverAtStop([](native::EtwEventSink& sink) {
    native::EtwEvent event;
    event.provider = etw::kProcessClass;
    event.version = kUnknownVersion;
    event.opcode = etw::process_op::kStart;
    sink.OnEvent(event);
    sink.OnEvent(event);
  });
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  EXPECT_TRUE(sessions.Stop());
  EXPECT_EQ(log_.Count(L"no built-in layout for kernel event Process opcode 1 version 238"), 1U);
  EXPECT_EQ(log_.Count(L"no built-in layout"), 1U);
}

TEST_F(CaptureSessionsTest, ASecondStartWhileRunningIsRefused) {
  CaptureSessions sessions(workers_, log_, Backend());
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  const Result<void> again = sessions.Start(SmallOptions(), std::stop_token());
  ASSERT_FALSE(again.has_value());
  EXPECT_EQ(again.error().code(), kErrorInvalidState);
  EXPECT_EQ(sessions.state(), CaptureState::kRunning);
}

TEST_F(CaptureSessionsTest, AnUnelevatedStartStartsNothing) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->elevated = false;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  const Result<void> started = sessions.Start(SmallOptions(), std::stop_token());
  ASSERT_FALSE(started.has_value());
  EXPECT_EQ(started.error().code(), kErrorElevation);
  EXPECT_TRUE(calls_->Taken().empty());
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
}

TEST_F(CaptureSessionsTest, AFailedSecondSessionStopsTheFirst) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->fail_kernel = true;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  const Result<void> started = sessions.Start(SmallOptions(), std::stop_token());
  ASSERT_FALSE(started.has_value());
  EXPECT_EQ(started.error().code(), kErrorBadLength);
  EXPECT_EQ(calls_->Taken(), (std::vector<std::wstring>{L"open objects", L"start capture",
                                                        L"start kernel", L"stop capture"}));
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
}

TEST_F(CaptureSessionsTest, AConsumerThatEndsLeavesTheStateEndedUntilStop) {
  std::unique_ptr<FakeBackend> backend = Backend();
  const std::shared_ptr<FakeSource> kernel = backend->kernel_source;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  kernel->End(Error::Win32(kErrorBadLength, L"ProcessTrace"));
  EXPECT_TRUE(StateBecomes(sessions, CaptureState::kEnded));
  EXPECT_EQ(sessions.ended().value_or(Error::Win32(0, L"none")).code(), kErrorBadLength);
  EXPECT_FALSE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  EXPECT_FALSE(sessions.Stop()) << "the events after the failure are missing";
  EXPECT_EQ(sessions.drain_error().value_or(Error::Win32(0, L"none")).code(), kErrorBadLength);
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
}

// The stop's own end is not kept, and a consumer's end in the next capture is.
TEST_F(CaptureSessionsTest, AConsumerThatEndsAfterARestartIsKept) {
  std::unique_ptr<FakeBackend> backend = Backend();
  const std::shared_ptr<FakeSource> kernel = backend->kernel_source;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  EXPECT_TRUE(sessions.Stop());
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  kernel->End(Error::Win32(kErrorBadLength, L"ProcessTrace"));
  EXPECT_TRUE(StateBecomes(sessions, CaptureState::kEnded));
  EXPECT_EQ(sessions.ended().value_or(Error::Win32(0, L"none")).code(), kErrorBadLength);
  EXPECT_FALSE(sessions.Stop());
}

}  // namespace
}  // namespace qi::capture
