// A Capture over a fake backend whose read finds one open key, a clock the test sets, and events of
// that key.

#pragma once

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "fake_capture_backend.h"
#include "merge_pump.h"
#include "merge_rig.h"
#include "qi/capture/capture.h"
#include "qi/capture/decoders.h"
#include "qi/capture/event_store.h"
#include "qi/capture/open_objects.h"
#include "qi/native/etw_calls.h"
#include "qi/native/performance_clock.h"
#include "qi/native/system_info.h"
#include "qi/native/threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"
#include "synthetic_events.h"

namespace qi::capture::test {

inline constexpr std::chrono::seconds kEffect{30};  // Only a defect reaches it.

[[nodiscard]] inline bool Eventually(const std::function<bool()>& holds) {
  const auto deadline = std::chrono::steady_clock::now() + kEffect;
  while (!holds()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::yield();
  }
  return true;
}

inline constexpr std::int64_t kRead =
    10'000;  // The time of the read, where the test's clock stands.
inline constexpr std::int64_t kWindowMs = 2000;
inline constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'1000;
inline constexpr const wchar_t* kKeyName = L"\\REGISTRY\\MACHINE\\MOCK";
// Kernel-Registry's event ids.
inline constexpr std::uint16_t kOpenKey = 2;
inline constexpr std::uint16_t kQueryKey = 4;
inline constexpr std::uint16_t kCloseKey = 13;

[[nodiscard]] inline EventBuilder QueryOf() {
  EventBuilder built;
  built.Pointer(L"KeyObject", kKeyObject).U32(L"Status", 0).U32(L"InfoClass", 2);
  return built;
}

inline constexpr std::int64_t kBeforeRead = kRead - 10;

struct KeyEvent {
  std::uint16_t id = kQueryKey;
  std::int64_t time = kBeforeRead;
  CaptureThread caller{};  // Tid 0: a mock thread.
};

inline void DeliverEvent(native::EtwEventSink& sink, const KeyEvent& one) {
  const EventBuilder built = QueryOf();
  native::EtwEvent event = built.Event(kKernelRegistryProvider, one.id);
  event.timestamp = one.time;
  if (one.caller.tid != 0) {
    event.pid = one.caller.pid;
    event.tid = one.caller.tid;
  }
  sink.OnEvent(event);
}

// The thread that starts the capture, called on it.
[[nodiscard]] inline CaptureThread Self() {
  return {.pid = native::CurrentProcessId(), .tid = native::CurrentThreadId()};
}

[[nodiscard]] inline std::vector<std::wstring> Named() { return {kKeyName}; }
[[nodiscard]] inline std::vector<std::wstring> Unnamed() { return {L""}; }

// Full turns of the merge that wait in the manifest channel.
inline constexpr int kBacklogTurns = 4;
inline constexpr std::size_t kBacklogEvents = kBacklogTurns * detail::MergePump::kChannelRecords;

// Once armed, holds the merge at its next look at the clock, and tells while a backlog still waits
// whether the names are settled.
class BacklogGate {
 public:
  explicit BacklogGate(test_support::RecordingLogSink& log) : log_(&log) {}

  void Look() {
    if (!armed_.load()) {
      return;
    }
    const int look = looks_.fetch_add(1);
    if (look == 0) {
      EXPECT_TRUE(Eventually([this] { return released_.load(); }));
    } else if (look == kBacklogTurns - 1) {  // At most as many turns are done, and at least one.
      settled_.store(log_->Count(L"INFO open registry keys") != 0);
      armed_.store(false);
    }
  }
  void Hold() {
    looks_.store(0);
    released_.store(false);
    armed_.store(true);
    EXPECT_TRUE(Eventually([this] { return looks_.load() == 1; }));
  }
  [[nodiscard]] bool ReleaseAndSeeSettled() {
    released_.store(true);
    EXPECT_TRUE(Eventually([this] { return !armed_.load(); }));
    return settled_.load();
  }

 private:
  test_support::RecordingLogSink* log_;
  std::atomic<bool> armed_ = false;
  std::atomic<bool> released_ = false;
  std::atomic<bool> settled_ = false;
  std::atomic<int> looks_ = 0;
};

class CaptureOpenKeysTest : public CaptureFixture {
 public:
  [[nodiscard]] std::unique_ptr<Capture> Make(std::unique_ptr<FakeBackend> backend) {
    constexpr std::int64_t kMilliseconds = 1000;
    return std::make_unique<Capture>(
        workers_, log_, std::move(backend),
        CaptureEnvironment{.clock =
                               [now = now_] {
                                 return native::PerformanceClock{.frequency = kMilliseconds,
                                                                 .counter = now->load(),
                                                                 .system_time = 1};
                               },
                           .now =
                               [now = now_, looks = looks_, gate = gate_] {
                                 looks->fetch_add(1);
                                 gate->Look();
                                 return now->load();
                               },
                           .read_command_line = {}});
  }
  [[nodiscard]] std::unique_ptr<FakeBackend> KeyBackend() { return WithKey(Backend()); }
  // `backend` with a read that finds one key at kRead. The key's query comes just before.
  [[nodiscard]] std::unique_ptr<FakeBackend> WithKey(std::unique_ptr<FakeBackend> backend) {
    source_ = backend->manifest_source;
    backend->layout = QueryOf().layout();
    backend->read_keys = [source = backend->manifest_source] {
      EXPECT_TRUE(source->Deliver([](native::EtwEventSink& sink) { DeliverEvent(sink, {}); }));
      return OpenKeys{.time = kRead,
                      .end = kRead,
                      .keys = {{.object = kKeyObject, .name = kKeyName}},
                      .refused = 2};
    };
    return backend;
  }
  // The manifest session delivers `events`.
  void Deliver(const std::vector<KeyEvent>& events) {
    EXPECT_TRUE(source_->Deliver([&events](native::EtwEventSink& sink) {
      for (const KeyEvent& one : events) {
        DeliverEvent(sink, one);
      }
    }));
  }
  // What consumers that are behind still bring from before the read: the reading thread's own
  // queries, and another process's close of the key and open of the next at its address.
  [[nodiscard]] static std::vector<KeyEvent> Backlog() {
    return {{.time = kRead - 4, .caller = Self()}, {.id = kCloseKey, .time = kRead - 4},
            {.id = kOpenKey, .time = kRead - 3},   {.time = kRead - 2},
            {.time = kRead - 1, .caller = Self()}, {.time = kRead + kWindowMs}};
  }
  // The window has passed since the read, and an event as new came.
  void PassTheWindow() {
    now_->store(kRead + kWindowMs);
    Deliver({{.time = kRead + kWindowMs}});
  }
  // The merge has done some whole turns with what it can see now: each looks at the clock.
  void LetTheMergeTurn() {
    constexpr int kLooks = 8;
    const int from = looks_->load();
    EXPECT_TRUE(Eventually([&] { return looks_->load() >= from + kLooks; }));
  }
  // Whether the merge has settled the names while events from before the read fill its queue and
  // the clock is at `now`. `meanwhile` runs before the merge goes on.
  [[nodiscard]] bool SettledUnderABacklog(std::int64_t now,
                                          const std::function<void()>& meanwhile = {}) {
    gate_->Hold();
    Deliver(std::vector<KeyEvent>(kBacklogEvents));
    if (meanwhile) {
      meanwhile();
    }
    now_->store(now);
    return gate_->ReleaseAndSeeSettled();
  }
  // The paths of the first `count` rows, once stored; fewer after kEffect.
  [[nodiscard]] static std::vector<std::wstring> Paths(const Capture& capture,
                                                       std::size_t count = 1) {
    EXPECT_TRUE(Eventually([&] { return capture.view()->events >= count; }));
    std::vector<std::wstring> paths;
    for (const Row& row : RowsOf(*capture.view()->store)) {
      paths.push_back(row.path);
    }
    return paths;
  }

  std::shared_ptr<FakeSource> source_;  // KeyBackend's manifest session.
  std::shared_ptr<BacklogGate> gate_ = std::make_shared<BacklogGate>(log_);
  std::shared_ptr<std::atomic<int>> looks_ = std::make_shared<std::atomic<int>>(0);
  std::shared_ptr<std::atomic<std::int64_t>> now_ =
      std::make_shared<std::atomic<std::int64_t>>(kRead);
  // Starts `capture` on a worker; the result comes in `started`.
  void StartOnAWorker(Capture& capture, const std::shared_ptr<StopResult>& started) {
    static_cast<void>(workers_.Submit(
        workers::Pool::kIo, L"capture start", [&capture, started](const std::stop_token& stop) {
          started->Set(capture.Start(SmallOptions(), StoreLimits{}, stop).has_value());
        }));
  }
};

}  // namespace qi::capture::test
