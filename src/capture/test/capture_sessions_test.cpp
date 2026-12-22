// CaptureSessions over a fake backend on Workers: the start sequence and its order, the stop
// sequence (sessions, then consumers on one deadline, then traces) and its idempotence, the
// consumer wait outside the session lock (a Start, a second Stop and the shutdown's stop during
// it), the loss report on the user's stop only, an unelevated start, a failed second session, a
// consumer that ends (the state reads kEnded, never kRunning), and a quit during the open-handle
// snapshot. No qi- thread is left after any of them.

#include "qi/capture/capture_sessions.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/capture/capture_specs.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/record_channel.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/etw/session_lock.h"
#include "qi/native/etw_calls.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/operation.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"
#include "synthetic_events.h"

namespace qi::capture {
namespace {

constexpr std::chrono::seconds kBound{5};
constexpr std::chrono::seconds kWait{2};  // The stop bound of a stop the tests act during.
constexpr std::chrono::milliseconds kAtOnce{500};
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorBadLength = 24;
constexpr std::uint32_t kErrorBusy = 170;
constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::uint32_t kErrorInvalidState = 5023;
constexpr ChannelLimits kSmall{.records = 16, .bytes = 4096, .max_record_bytes = 1024};

// What the fake backend was asked, in order.
struct Calls {
  std::mutex mutex;
  std::vector<std::wstring> log;

  void Add(std::wstring call) {
    const std::scoped_lock lock(mutex);
    log.push_back(std::move(call));
  }
  [[nodiscard]] std::vector<std::wstring> Taken() {
    const std::scoped_lock lock(mutex);
    return log;
  }
};

// Blocks in Process until Close, until its session stops (unless it outlives the stop), or until
// the test ends it with an error. Records each Close.
class FakeSource final : public etw::TraceSource {
 public:
  FakeSource(std::wstring kind, std::shared_ptr<Calls> calls)
      : kind_(std::move(kind)), calls_(std::move(calls)) {}

  Result<void> Process() override {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return closed_ || drained_ || failure_.has_value(); });
    if (failure_) {
      return std::unexpected(*failure_);
    }
    if (drained_) {
      return {};
    }
    return std::unexpected(Error::Win32(kErrorCancelled, L"ProcessTrace"));
  }
  void Close() noexcept override {
    try {
      calls_->Add(L"close " + kind_);
    } catch (...) {
      return;
    }
    const std::scoped_lock lock(mutex_);
    closed_ = true;
    changed_.notify_all();
  }
  // A new session's trace: a later start opens the source again.
  void Reopen() {
    const std::scoped_lock lock(mutex_);
    closed_ = false;
    drained_ = false;
    failure_.reset();
  }
  void End(const Error& error) {
    const std::scoped_lock lock(mutex_);
    failure_ = error;
    changed_.notify_all();
  }
  // The session's stop no longer ends Process: only Close does.
  void OutliveStop() {
    const std::scoped_lock lock(mutex_);
    outlives_stop_ = true;
  }
  // The session stopped: Process returns once its last buffers are delivered.
  void SessionStopped() {
    const std::scoped_lock lock(mutex_);
    if (outlives_stop_) {
      return;
    }
    drained_ = true;
    changed_.notify_all();
  }

 private:
  std::wstring kind_;
  std::shared_ptr<Calls> calls_;
  std::mutex mutex_;
  std::condition_variable changed_;
  bool closed_ = false;
  bool drained_ = false;
  bool outlives_stop_ = false;
  std::optional<Error> failure_;
};

class FakeSession final : public etw::TraceSession {
 public:
  FakeSession(std::wstring kind, std::shared_ptr<Calls> calls, std::shared_ptr<FakeSource> source,
              std::uint32_t events_lost)
      : kind_(std::move(kind)),
        calls_(std::move(calls)),
        source_(std::move(source)),
        events_lost_(events_lost) {}

  Result<std::shared_ptr<etw::TraceSource>> Open(
      std::shared_ptr<native::EtwEventSink> sink) override {
    calls_->Add(L"open " + kind_);
    source_->Reopen();
    sink_ = std::move(sink);
    return std::shared_ptr<etw::TraceSource>(source_);
  }
  Result<void> EnableProviders() override {
    calls_->Add(L"enable " + kind_);
    return {};
  }
  Result<native::EtwLosses> Losses() override {
    return native::EtwLosses{.events_lost = events_lost_, .real_time_buffers_lost = 0};
  }
  void Stop() noexcept override {
    try {
      calls_->Add(L"stop " + kind_);
      source_->SessionStopped();
    } catch (...) {
      return;
    }
  }

 private:
  std::wstring kind_;
  std::shared_ptr<Calls> calls_;
  std::shared_ptr<FakeSource> source_;
  std::shared_ptr<native::EtwEventSink> sink_;
  std::uint32_t events_lost_;
};

class FakeBackend final : public CaptureBackend {
 public:
  explicit FakeBackend(std::shared_ptr<Calls> log) : calls(std::move(log)) {}

  std::shared_ptr<Calls> calls;
  bool elevated = true;
  bool fail_kernel = false;
  bool wait_for_stop = false;     // ReadOpenObjects returns only once its stop is requested.
  std::uint32_t events_lost = 0;  // What each session's Losses reports.
  std::shared_ptr<FakeSource> manifest_source = std::make_shared<FakeSource>(L"capture", calls);
  std::shared_ptr<FakeSource> kernel_source = std::make_shared<FakeSource>(L"kernel", calls);
  std::shared_ptr<std::atomic<bool>> reading = std::make_shared<std::atomic<bool>>(false);

  bool Elevated() override { return elevated; }
  OpenObjects ReadOpenObjects(const std::stop_token& stop) override {
    calls->Add(L"open objects");
    reading->store(true);
    if (wait_for_stop) {
      std::mutex mutex;
      std::condition_variable_any changed;
      std::unique_lock lock(mutex);
      changed.wait(lock, stop, [] { return false; });
    }
    OpenObjects open;
    open.files.push_back({.object = 1, .name = L"\\Device\\HarddiskVolume9\\mock\\open.txt"});
    return open;
  }
  Result<std::unique_ptr<etw::TraceSession>> Start(const etw::SessionSpec& spec) override {
    calls->Add(L"start " + spec.kind);
    if (spec.kind == L"kernel" && fail_kernel) {
      return std::unexpected(Error::Win32(kErrorBadLength, L"StartTraceW(kernel)"));
    }
    return std::make_unique<FakeSession>(
        spec.kind, calls, spec.kind == L"kernel" ? kernel_source : manifest_source, events_lost);
  }
  Result<void> StopByName(const etw::SessionSpec& spec) override {
    calls->Add(L"stop by name " + spec.kind);
    return {};
  }
  etw::LayoutLookup Layouts() override { return test::LookupOf(std::nullopt); }
};

// The sorted qi- thread names once they equal `expected`, or when kBound passes: a thread names
// itself once it runs.
[[nodiscard]] std::vector<std::wstring> ThreadsBecome(const std::vector<std::wstring>& expected) {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  for (;;) {
    std::vector<std::wstring> threads = test_support::QiThreadNames();
    std::ranges::sort(threads);
    if (threads == expected || std::chrono::steady_clock::now() >= deadline) {
      return threads;
    }
    std::this_thread::yield();
  }
}

// A Stop's result, set on a worker.
class StopResult {
 public:
  void Set(bool drained) {
    const std::scoped_lock lock(mutex_);
    drained_ = drained;
    changed_.notify_all();
  }
  // The result once set, or nullopt when kBound passes first.
  [[nodiscard]] std::optional<bool> Wait() {
    std::unique_lock lock(mutex_);
    changed_.wait_for(lock, kBound, [this] { return drained_.has_value(); });
    return drained_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  std::optional<bool> drained_;
};

// The qi-etw- threads left once none is, or when kBound passes. A pool thread stays until the
// shutdown.
[[nodiscard]] std::vector<std::wstring> ConsumerThreadsAfter() {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  for (;;) {
    std::vector<std::wstring> threads = test_support::QiThreadNames();
    std::erase_if(threads, [](const std::wstring& name) { return !name.starts_with(L"qi-etw-"); });
    if (threads.empty() || std::chrono::steady_clock::now() >= deadline) {
      return threads;
    }
    std::this_thread::yield();
  }
}

// How many of `calls` equal `call`.
[[nodiscard]] std::size_t CountOf(const std::vector<std::wstring>& calls,
                                  const std::wstring& call) {
  return static_cast<std::size_t>(std::ranges::count(calls, call));
}

[[nodiscard]] CaptureOptions SmallOptions() {
  CaptureOptions options;
  options.manifest_channel = kSmall;
  options.kernel_channel = kSmall;
  return options;
}

class CaptureSessionsTest : public ::testing::Test {
 public:
  void TearDown() override {
    workers_.Shutdown(workers::Trigger::kRunEnd);
    EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  }

  [[nodiscard]] std::unique_ptr<FakeBackend> Backend() {
    return std::make_unique<FakeBackend>(calls_);
  }

  // Starts a capture whose consumers outlive the sessions' stop, then a Stop on a worker; returns
  // once that Stop waits for the consumers (both sessions stopped), with its result to come in
  // `stopped`.
  void StopIntoTheWait(CaptureSessions& sessions, const std::shared_ptr<StopResult>& stopped) {
    CaptureOptions options = SmallOptions();
    options.stop_bound = kWait;
    ASSERT_TRUE(sessions.Start(options, std::stop_token()).has_value());
    static_cast<void>(workers_.Submit(
        workers::Pool::kIo, L"capture stop",
        [&sessions, stopped](const std::stop_token& /*stop*/) { stopped->Set(sessions.Stop()); }));
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (sessions.state() != CaptureState::kStopping &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    ASSERT_EQ(sessions.state(), CaptureState::kStopping);
  }

  // A backend whose consumers outlive the sessions' stop.
  [[nodiscard]] std::unique_ptr<FakeBackend> OutlivingBackend() {
    std::unique_ptr<FakeBackend> backend = Backend();
    backend->manifest_source->OutliveStop();
    backend->kernel_source->OutliveStop();
    return backend;
  }

  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  std::shared_ptr<Calls> calls_ = std::make_shared<Calls>();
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

// Two consumers that outlive their sessions' stop share one deadline, then their traces close.
TEST_F(CaptureSessionsTest, ConsumersThatOutliveTheStopShareOneDeadline) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->manifest_source->OutliveStop();
  backend->kernel_source->OutliveStop();
  CaptureSessions sessions(workers_, log_, std::move(backend));
  CaptureOptions options = SmallOptions();
  options.stop_bound = std::chrono::seconds{1};
  ASSERT_TRUE(sessions.Start(options, std::stop_token()).has_value());
  const auto before = std::chrono::steady_clock::now();
  EXPECT_FALSE(sessions.Stop());
  const auto took = std::chrono::steady_clock::now() - before;
  EXPECT_GE(took, options.stop_bound * 9 / 10);
  EXPECT_LT(took, options.stop_bound * 3 / 2) << "one deadline for both, not one each";
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
}

// The consumer wait runs without the session lock: a Start during it fails at once, and a loss
// poll returns at once.
TEST_F(CaptureSessionsTest, AStartDuringTheConsumerWaitFailsAtOnce) {
  CaptureSessions sessions(workers_, log_, OutlivingBackend());
  auto stopped = std::make_shared<StopResult>();
  StopIntoTheWait(sessions, stopped);
  const auto before = std::chrono::steady_clock::now();
  const Result<void> started = sessions.Start(SmallOptions(), std::stop_token());
  static_cast<void>(sessions.PollLosses());
  EXPECT_LT(std::chrono::steady_clock::now() - before, kAtOnce);
  ASSERT_FALSE(started.has_value());
  EXPECT_EQ(started.error().code(), kErrorBusy);
  EXPECT_EQ(sessions.state(), CaptureState::kStopping);
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(false));
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  EXPECT_TRUE(ConsumerThreadsAfter().empty()) << "both traces closed at the deadline";
}

// A Stop during another's consumer wait runs no second sequence and returns the first's result.
TEST_F(CaptureSessionsTest, TwoConcurrentStopsRunOneSequence) {
  CaptureSessions sessions(workers_, log_, OutlivingBackend());
  auto stopped = std::make_shared<StopResult>();
  StopIntoTheWait(sessions, stopped);
  const auto before = std::chrono::steady_clock::now();
  EXPECT_FALSE(sessions.Stop()) << "the first stop's result: its consumers outlived the deadline";
  EXPECT_LT(std::chrono::steady_clock::now() - before, kWait * 3 / 2) << "the first's deadline";
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  const std::vector<std::wstring> calls = calls_->Taken();
  for (const wchar_t* call : {L"stop capture", L"stop kernel", L"close capture", L"close kernel"}) {
    EXPECT_EQ(CountOf(calls, call), 1U) << call;
  }
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(false));
  EXPECT_TRUE(ConsumerThreadsAfter().empty());
}

// The shutdown's stop, here the destructor's, during a Stop's consumer wait finds the lock free:
// it stops both sessions by name at once, with no WARN, and the Stop closes its traces at its
// deadline.
TEST_F(CaptureSessionsTest, TheShutdownStopDuringTheConsumerWaitStopsByNameAtOnce) {
  auto sessions = std::make_unique<CaptureSessions>(workers_, log_, OutlivingBackend());
  auto stopped = std::make_shared<StopResult>();
  StopIntoTheWait(*sessions, stopped);
  const auto before = std::chrono::steady_clock::now();
  sessions.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - before, etw::kStopLockBound);
  const std::vector<std::wstring> calls = calls_->Taken();
  EXPECT_EQ(CountOf(calls, L"stop by name capture"), 1U);
  EXPECT_EQ(CountOf(calls, L"stop by name kernel"), 1U);
  EXPECT_EQ(CountOf(calls, L"close capture"), 0U) << "the Stop closes its traces";
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(false));
  EXPECT_EQ(CountOf(calls_->Taken(), L"close capture"), 1U);
  EXPECT_TRUE(ConsumerThreadsAfter().empty());
}

// Shutdown step 4 stops a running capture without the loss report; the user's Stop reports.
TEST_F(CaptureSessionsTest, TheShutdownStopReportsNoLosses) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->events_lost = 3;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_EQ(sessions.state(), CaptureState::kStopped);
  EXPECT_EQ(CountOf(calls_->Taken(), L"stop kernel"), 1U);
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
}

TEST_F(CaptureSessionsTest, TheUsersStopReportsTheSessionsLosses) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->events_lost = 3;
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  EXPECT_TRUE(sessions.Stop());
  EXPECT_EQ(log_.Count(L"events lost by the sessions: 6 events"), 1U);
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
  EXPECT_EQ(started.error().code(), kErrorAccessDenied);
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
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (sessions.state() == CaptureState::kRunning &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  EXPECT_EQ(sessions.state(), CaptureState::kEnded);
  EXPECT_EQ(sessions.ended().value_or(Error::Win32(0, L"none")).code(), kErrorBadLength);
  EXPECT_FALSE(sessions.Start(SmallOptions(), std::stop_token()).has_value());
  EXPECT_TRUE(sessions.Stop());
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
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (sessions.state() == CaptureState::kRunning &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  EXPECT_EQ(sessions.state(), CaptureState::kEnded);
  EXPECT_EQ(sessions.ended().value_or(Error::Win32(0, L"none")).code(), kErrorBadLength);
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

}  // namespace
}  // namespace qi::capture
