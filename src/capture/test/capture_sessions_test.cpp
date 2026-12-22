// CaptureSessions over a fake backend on Workers: the start sequence and its order, the stop
// sequence (sessions, then consumers on one deadline, then traces) and its idempotence, an
// unelevated start, a failed second session, a consumer that ends (the state reads kEnded, never
// kRunning), and a quit during the open-handle snapshot. No qi- thread is left after any of them.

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
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorBadLength = 24;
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
  FakeSession(std::wstring kind, std::shared_ptr<Calls> calls, std::shared_ptr<FakeSource> source)
      : kind_(std::move(kind)), calls_(std::move(calls)), source_(std::move(source)) {}

  Result<std::shared_ptr<etw::TraceSource>> Open(
      std::shared_ptr<native::EtwEventSink> sink) override {
    calls_->Add(L"open " + kind_);
    sink_ = std::move(sink);
    return std::shared_ptr<etw::TraceSource>(source_);
  }
  Result<void> EnableProviders() override {
    calls_->Add(L"enable " + kind_);
    return {};
  }
  Result<native::EtwLosses> Losses() override {
    return native::EtwLosses{.events_lost = 0, .real_time_buffers_lost = 0};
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
};

class FakeBackend final : public CaptureBackend {
 public:
  explicit FakeBackend(std::shared_ptr<Calls> log) : calls(std::move(log)) {}

  std::shared_ptr<Calls> calls;
  bool elevated = true;
  bool fail_kernel = false;
  bool wait_for_stop = false;  // ReadOpenObjects returns only once its stop is requested.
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
    return std::make_unique<FakeSession>(spec.kind, calls,
                                         spec.kind == L"kernel" ? kernel_source : manifest_source);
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
