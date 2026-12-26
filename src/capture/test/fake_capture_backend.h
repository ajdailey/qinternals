// A CaptureBackend without Windows sessions, for the CaptureSessions tests: it records its calls in
// order, and its trace sources, open-handle snapshot and session faults are the test's to set.

#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/capture/capture_sessions.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/record_channel.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/consumer.h"
#include "qi/etw/schema_cache.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/native/etw_calls.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"
#include "synthetic_events.h"

namespace qi::capture::test {

inline constexpr std::chrono::seconds kBound{5};
// The stop bound of a stop the test ends by draining the sources: only a defect reaches it.
inline constexpr std::chrono::seconds kHeld{30};
inline constexpr std::uint32_t kErrorElevation = 740;
inline constexpr std::uint32_t kErrorBadLength = 24;
inline constexpr std::uint32_t kErrorBusy = 170;
inline constexpr std::uint32_t kErrorCancelled = 1223;
inline constexpr std::uint32_t kErrorInvalidState = 5023;
inline constexpr std::uint32_t kErrorInvalidParameter = 87;
inline constexpr ChannelLimits kSmall{.records = 16, .bytes = 4096, .max_record_bytes = 1024};

// What the fake backend was asked, in order.
struct Calls {
  std::mutex mutex;
  std::condition_variable changed;
  std::vector<std::wstring> log;

  void Add(std::wstring call) {
    const std::scoped_lock lock(mutex);
    log.push_back(std::move(call));
    changed.notify_all();
  }
  // Whether `call` came, within kHeld.
  [[nodiscard]] bool Came(const std::wstring& call) {
    std::unique_lock lock(mutex);
    return changed.wait_for(lock, kHeld,
                            [this, &call] { return std::ranges::contains(log, call); });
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
    changed_.wait(lock, [this] { return !held_ || closed_ || drained_ || failure_.has_value(); });
    if (held_ && drained_) {
      return std::unexpected(Error::Win32(kErrorInvalidParameter, L"ProcessTrace"));
    }
    if (!held_ && !closed_ && !drained_ && sink_) {
      if (logs_first_) {
        calls_->Add(L"deliver " + kind_);  // Without a hold its place in the order varies.
      }
      const std::shared_ptr<native::EtwEventSink> sink = sink_;
      lock.unlock();
      sink->OnEvent({});  // Of no provider a decoder reads. A real trace's first takes longer.
      lock.lock();
    }
    for (;;) {
      changed_.wait(lock,
                    [this] { return closed_ || drained_ || failure_.has_value() || events_; });
      const std::shared_ptr<native::EtwEventSink> sink = sink_;
      if (!events_ || !sink) {
        break;
      }
      lock.unlock();
      events_(*sink);
      lock.lock();
      events_ = nullptr;
      changed_.notify_all();
    }
    if (failure_) {
      return std::unexpected(*failure_);
    }
    if (drained_) {
      const std::shared_ptr<native::EtwEventSink> sink = sink_;
      lock.unlock();
      if (last_buffers_ && sink) {
        last_buffers_(*sink);
      }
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
    sink_.reset();
    changed_.notify_all();
  }
  // Has Process deliver `events` while its session runs; whether it has, within kHeld.
  [[nodiscard]] bool Deliver(std::function<void(native::EtwEventSink&)> events) {
    std::unique_lock lock(mutex_);
    events_ = std::move(events);
    changed_.notify_all();
    return changed_.wait_for(lock, kHeld, [this] { return !events_; });
  }
  // What Process delivers after the session's stop, before it returns. Set before a start.
  void DeliverAtStop(std::function<void(native::EtwEventSink&)> last_buffers) {
    last_buffers_ = std::move(last_buffers);
  }
  // A new session's trace: a later start opens the source again.
  void Reopen(std::shared_ptr<native::EtwEventSink> sink) {
    const std::scoped_lock lock(mutex_);
    sink_ = std::move(sink);
    closed_ = false;
    drained_ = false;
    failure_.reset();
  }
  // Process does not read its session until ReleaseProcess; a session that stops first fails it
  // with ERROR_INVALID_PARAMETER, as ProcessTrace fails. Set before a start.
  void HoldProcess() {
    const std::scoped_lock lock(mutex_);
    held_ = true;
    logs_first_ = true;
  }
  void ReleaseProcess() {
    const std::scoped_lock lock(mutex_);
    held_ = false;
    changed_.notify_all();
  }
  void End(const Error& error) {
    const std::scoped_lock lock(mutex_);
    failure_ = error;
    changed_.notify_all();
  }
  // The session's stop no longer ends Process: only Close or Drain does.
  void OutliveStop() {
    const std::scoped_lock lock(mutex_);
    outlives_stop_ = true;
  }
  // The session stopped: Process returns once its last buffers are delivered.
  void SessionStopped() {
    const std::scoped_lock lock(mutex_);
    if (!outlives_stop_) {
      drained_ = true;
      changed_.notify_all();
    }
  }
  // Ends Process as the session's stop does, for a source that outlives the stop.
  void Drain() {
    const std::scoped_lock lock(mutex_);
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
  bool held_ = false;
  bool logs_first_ = false;  // It was held once: the first event goes into the calls.
  std::optional<Error> failure_;
  std::shared_ptr<native::EtwEventSink> sink_;
  std::function<void(native::EtwEventSink&)> last_buffers_;
  std::function<void(native::EtwEventSink&)> events_;  // Deliver's, until they are.
};

// What each fake session loses and which of its calls fail.
struct SessionFaults {
  std::uint32_t lost = 0;                     // Losses' events_lost,
  std::uint32_t lost_at_stop = 0;             // and those Stop returns.
  std::function<std::uint32_t()> lost_now{};  // In place of `lost`, when set.
  std::optional<Error> stop{};                // Stop's failure.
  std::optional<Error> enable{};              // EnableProviders' failure,
  std::optional<Error> refused{};             // and the refused stack filter it returns.
  std::optional<Error> filter{};              // EnableFilterEvents' failure,
  std::optional<Error> flush{};               // and Flush's.
};

class FakeSession final : public etw::TraceSession {
 public:
  FakeSession(std::wstring kind, std::shared_ptr<Calls> calls, std::shared_ptr<FakeSource> source,
              SessionFaults faults)
      : kind_(std::move(kind)),
        calls_(std::move(calls)),
        source_(std::move(source)),
        faults_(std::move(faults)) {}

  Result<std::shared_ptr<etw::TraceSource>> Open(
      std::shared_ptr<native::EtwEventSink> sink) override {
    calls_->Add(L"open " + kind_);
    source_->Reopen(std::move(sink));
    return std::shared_ptr<etw::TraceSource>(source_);
  }
  Result<std::optional<Error>> EnableProviders() override {
    calls_->Add(L"enable " + kind_);
    if (faults_.enable) {
      return std::unexpected(*faults_.enable);
    }
    return faults_.refused;
  }
  Result<void> Flush() override {
    calls_->Add(L"flush " + kind_);
    return faults_.flush ? Result<void>(std::unexpected(*faults_.flush)) : Result<void>();
  }
  Result<void> EnableFilterEvents() override {
    calls_->Add(L"filter " + kind_);
    return faults_.filter ? Result<void>(std::unexpected(*faults_.filter)) : Result<void>();
  }
  Result<native::EtwLosses> Losses() override {
    return native::EtwLosses{.events_lost = faults_.lost_now ? faults_.lost_now() : faults_.lost,
                             .real_time_buffers_lost = 0};
  }
  Result<native::EtwLosses> Stop() override {
    calls_->Add(L"stop " + kind_);
    source_->SessionStopped();
    if (faults_.stop) {
      return std::unexpected(*faults_.stop);
    }
    return native::EtwLosses{.events_lost = faults_.lost_at_stop, .real_time_buffers_lost = 0};
  }
  Result<void> StopByName() override {
    calls_->Add(L"session stop by name " + kind_);
    return {};
  }

 private:
  std::wstring kind_;
  std::shared_ptr<Calls> calls_;
  std::shared_ptr<FakeSource> source_;
  SessionFaults faults_;
};

// Holds the first `held` open-handle snapshots, whatever their stop tokens say, until the test
// releases each by its number, from 1.
class SnapshotGate {
 public:
  explicit SnapshotGate(int held = 1) : held_(held) {}

  // Called by each snapshot.
  void Pass() {
    std::unique_lock lock(mutex_);
    const int mine = ++entered_;
    changed_.notify_all();
    if (mine <= held_) {
      changed_.wait(lock, [this, mine] { return released_.contains(mine); });
    }
  }
  void Release(int snapshot = 1) {
    const std::scoped_lock lock(mutex_);
    released_.insert(snapshot);
    changed_.notify_all();
  }
  // Whether `count` snapshots have begun, within kBound.
  [[nodiscard]] bool Entered(int count) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, kBound, [this, count] { return entered_ >= count; });
  }

 private:
  int held_;
  std::mutex mutex_;
  std::condition_variable changed_;
  int entered_ = 0;
  std::set<int> released_;
};

class FakeBackend final : public CaptureBackend {
 public:
  explicit FakeBackend(std::shared_ptr<Calls> log) : calls(std::move(log)) {}

  std::shared_ptr<Calls> calls;
  bool elevated = true;
  bool fail_kernel = false;
  std::size_t names_given_up = 0;        // ReadOpenObjects' given_up.
  bool wait_for_stop = false;            // ReadOpenObjects returns only once its stop is requested.
  std::shared_ptr<SnapshotGate> gate{};  // ReadOpenObjects passes it, when set.
  bool keys_wait_for_stop = false;       // The same for ReadOpenKeys,
  std::shared_ptr<SnapshotGate> key_gate{};   // and the gate it passes.
  std::function<OpenKeys()> read_keys{};      // ReadOpenKeys' result, when set; it can throw.
  std::optional<native::EtwLayout> layout{};  // Of every event; without one none is decoded.
  std::function<void()> at_kernel_start{};    // Called by the kernel session's start, when set.
  SessionFaults faults{};
  std::shared_ptr<FakeSource> manifest_source = std::make_shared<FakeSource>(L"capture", calls);
  std::shared_ptr<FakeSource> kernel_source = std::make_shared<FakeSource>(L"kernel", calls);
  SessionFaults keys_faults{};  // The key rundown's.
  std::shared_ptr<FakeSource> keys_source = std::make_shared<FakeSource>(L"keys", calls);
  std::shared_ptr<std::atomic<bool>> reading = std::make_shared<std::atomic<bool>>(false);

  bool Elevated() override { return elevated; }
  OpenObjects ReadOpenObjects(const std::stop_token& stop) override {
    calls->Add(L"open objects");
    reading->store(true);
    if (gate) {
      gate->Pass();
    }
    if (wait_for_stop) {
      UntilStopped(stop);
    }
    OpenObjects open;
    open.given_up = names_given_up;
    open.files.push_back({.object = 1, .name = L"\\Device\\HarddiskVolume9\\mock\\open.txt"});
    return open;
  }
  OpenKeys ReadOpenKeys(const std::stop_token& stop) override {
    calls->Add(L"open keys");
    if (key_gate) {
      key_gate->Pass();
    }
    if (keys_wait_for_stop) {
      UntilStopped(stop);
    }
    return read_keys ? read_keys() : OpenKeys{};
  }
  Result<std::unique_ptr<etw::TraceSession>> Start(const etw::SessionSpec& spec) override {
    const bool plain = spec.kind == L"capture" && !spec.stacks;
    calls->Add(L"start " + spec.kind + (plain ? L" without stacks" : L""));
    if (spec.kind == L"kernel" && at_kernel_start) {
      at_kernel_start();
    }
    if (spec.kind == L"kernel" && fail_kernel) {
      return std::unexpected(Error::Win32(kErrorBadLength, L"StartTraceW(kernel)"));
    }
    const bool keys = spec.kind == L"keys";
    const auto& capture_source = spec.kind == L"kernel" ? kernel_source : manifest_source;
    return std::make_unique<FakeSession>(spec.kind, calls, keys ? keys_source : capture_source,
                                         keys ? keys_faults : faults);
  }
  Result<void> StopByName(const etw::SessionSpec& spec) override {
    calls->Add(L"stop by name " + spec.kind);
    return {};
  }
  etw::LayoutLookup Layouts() override { return LookupOf(layout); }

 private:
  static void UntilStopped(const std::stop_token& stop) {
    std::mutex mutex;
    std::condition_variable_any changed;
    std::unique_lock lock(mutex);
    changed.wait(lock, stop, [] { return false; });
  }
};

// The sorted qi- thread names once they equal `expected`, or when kBound passes: a thread names
// itself once it runs.
[[nodiscard]] inline std::vector<std::wstring> ThreadsBecome(
    const std::vector<std::wstring>& expected) {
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
[[nodiscard]] inline std::vector<std::wstring> ConsumerThreadsAfter() {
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
[[nodiscard]] inline std::size_t CountOf(const std::vector<std::wstring>& calls,
                                         const std::wstring& call) {
  return static_cast<std::size_t>(std::ranges::count(calls, call));
}

[[nodiscard]] inline bool StateBecomes(const CaptureSessions& sessions, CaptureState state) {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (sessions.state() != state && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  return sessions.state() == state;
}

[[nodiscard]] inline CaptureOptions SmallOptions() {
  CaptureOptions options;
  options.manifest_channel = kSmall;
  options.kernel_channel = kSmall;
  return options;
}

// CaptureSessions over a FakeBackend on Workers. No qi- thread is left after a test.
class CaptureFixture : public ::testing::Test {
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
  // `stopped`. The wait ends when the test drains the sources, or at `bound`.
  void StopIntoTheWait(CaptureSessions& sessions, const std::shared_ptr<StopResult>& stopped,
                       std::chrono::milliseconds bound = kHeld) {
    CaptureOptions options = SmallOptions();
    options.stop_bound = bound;
    ASSERT_TRUE(sessions.Start(options, std::stop_token()).has_value());
    StopOnAWorker(sessions, stopped);
    ASSERT_TRUE(StateBecomes(sessions, CaptureState::kStopping));
  }

  void StopOnAWorker(CaptureSessions& sessions, const std::shared_ptr<StopResult>& stopped) {
    static_cast<void>(workers_.Submit(
        workers::Pool::kIo, L"capture stop",
        [&sessions, stopped](const std::stop_token& /*stop*/) { stopped->Set(sessions.Stop()); }));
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

}  // namespace qi::capture::test
