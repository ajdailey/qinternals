// A capture's start while it reads the open keys: the sessions deliver, and the rows wait.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "fake_capture_backend.h"
#include "merge_rig.h"
#include "qi/capture/capture.h"
#include "qi/capture/decoders.h"
#include "qi/capture/event_store.h"
#include "qi/capture/open_objects.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"
#include "qi/native/performance_clock.h"
#include "qi/native/system_info.h"
#include "qi/native/threads.h"
#include "qi/workers/workers.h"
#include "synthetic_events.h"

namespace qi::capture {
namespace {

using test::FakeBackend;
using test::SnapshotGate;
using test::StopResult;

constexpr std::chrono::seconds kEffect{30};  // Only a defect reaches it.

[[nodiscard]] bool Eventually(const std::function<bool()>& holds) {
  const auto deadline = std::chrono::steady_clock::now() + kEffect;
  while (!holds()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::yield();
  }
  return true;
}

constexpr std::int64_t kRead = 10'000;  // The time of the read, where the test's clock stands.
constexpr std::int64_t kWindowMs = 2000;
constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'1000;
constexpr const wchar_t* kKeyName = L"\\REGISTRY\\MACHINE\\MOCK";
constexpr std::uint16_t kQueryKey = 4;  // Kernel-Registry's event id.

[[nodiscard]] test::EventBuilder QueryOf() {
  test::EventBuilder built;
  built.Pointer(L"KeyObject", kKeyObject).U32(L"Status", 0).U32(L"InfoClass", 2);
  return built;
}

// A query of the key just before the read, by `caller` or, with none, by a mock thread.
void DeliverQuery(native::EtwEventSink& sink, const CaptureThread& caller) {
  const test::EventBuilder built = QueryOf();
  native::EtwEvent event = built.Event(kKernelRegistryProvider, kQueryKey);
  event.timestamp = kRead - 1;
  if (caller.tid != 0) {
    event.pid = caller.pid;
    event.tid = caller.tid;
  }
  sink.OnEvent(event);
}

// What the thread that starts the capture does during its read.
[[nodiscard]] std::function<void(native::EtwEventSink&)> OwnQuery() {
  return
      [caller = CaptureThread{.pid = native::CurrentProcessId(), .tid = native::CurrentThreadId()}](
          native::EtwEventSink& sink) { DeliverQuery(sink, caller); };
}

[[nodiscard]] std::vector<std::wstring> Named() { return {kKeyName}; }
[[nodiscard]] std::vector<std::wstring> Unnamed() { return {L""}; }

class CaptureOpenKeysTest : public test::CaptureFixture {
 public:
  [[nodiscard]] std::unique_ptr<Capture> Make(std::unique_ptr<FakeBackend> backend) {
    constexpr std::int64_t kMilliseconds = 1000;
    return std::make_unique<Capture>(workers_, log_, std::move(backend),
                                     CaptureEnvironment{.clock =
                                                            [now = now_] {
                                                              return native::PerformanceClock{
                                                                  .frequency = kMilliseconds,
                                                                  .counter = now->load(),
                                                                  .system_time = 1};
                                                            },
                                                        .now = [now = now_] { return now->load(); },
                                                        .read_command_line = {}});
  }
  [[nodiscard]] std::unique_ptr<FakeBackend> KeyBackend() { return WithKey(Backend()); }
  // `backend` with a read that finds one key at kRead. The key's query comes just before.
  [[nodiscard]] static std::unique_ptr<FakeBackend> WithKey(std::unique_ptr<FakeBackend> backend) {
    backend->layout = QueryOf().layout();
    backend->read_keys = [source = backend->manifest_source] {
      EXPECT_TRUE(source->Deliver([](native::EtwEventSink& sink) { DeliverQuery(sink, {}); }));
      return OpenKeys{
          .time = kRead, .end = kRead, .keys = {{.object = kKeyObject, .name = kKeyName}}};
    };
    return backend;
  }
  // The window has passed since the read.
  void PassTheWindow() { now_->store(kRead + kWindowMs); }
  // The paths of the first `count` rows, once stored; fewer after kEffect.
  [[nodiscard]] static std::vector<std::wstring> Paths(const Capture& capture,
                                                       std::size_t count = 1) {
    EXPECT_TRUE(Eventually([&] { return capture.view()->events >= count; }));
    std::vector<std::wstring> paths;
    for (const test::Row& row : test::RowsOf(*capture.view()->store)) {
      paths.push_back(row.path);
    }
    return paths;
  }

  std::shared_ptr<std::atomic<std::int64_t>> now_ =
      std::make_shared<std::atomic<std::int64_t>>(kRead);
  // Starts `capture` on a worker; the result comes in `started`.
  void StartOnAWorker(Capture& capture, const std::shared_ptr<StopResult>& started) {
    static_cast<void>(workers_.Submit(
        workers::Pool::kIo, L"capture start", [&capture, started](const std::stop_token& stop) {
          started->Set(capture.Start(test::SmallOptions(), StoreLimits{}, stop).has_value());
        }));
  }
};

TEST_F(CaptureOpenKeysTest, TheKeysAreReadOnceTheProvidersAreEnabled) {
  const std::unique_ptr<Capture> capture = Make(Backend());
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  const std::vector<std::wstring> calls = calls_->Taken();
  const auto read = std::ranges::find(calls, L"open keys");
  ASSERT_NE(read, calls.end());
  EXPECT_LT(std::ranges::find(calls, L"enable capture"), read);
  EXPECT_TRUE(capture->Stop());
}

TEST_F(CaptureOpenKeysTest, AStopDuringTheReadCancelsTheStart) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->keys_wait_for_stop = true;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  const auto started = std::make_shared<StopResult>();
  StartOnAWorker(*capture, started);
  ASSERT_TRUE(calls_->Came(L"open keys"));
  EXPECT_EQ(capture->phase(), CapturePhase::kStarting);
  static_cast<void>(capture->Stop());
  EXPECT_EQ(started->Wait(), std::optional<bool>(false));
  EXPECT_EQ(capture->phase(), CapturePhase::kStopped);
  EXPECT_EQ(test::CountOf(calls_->Taken(), L"stop capture"), 1U);
  EXPECT_EQ(test::ConsumerThreadsAfter(), std::vector<std::wstring>{});
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
}

TEST_F(CaptureOpenKeysTest, AClearDuringTheReadIsDoneAndTheStartGoesOn) {
  std::unique_ptr<FakeBackend> backend = Backend();
  const auto gate = std::make_shared<SnapshotGate>();
  backend->key_gate = gate;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  const auto started = std::make_shared<StopResult>();
  StartOnAWorker(*capture, started);
  ASSERT_TRUE(gate->Entered(1));
  const std::uint64_t generation = capture->view()->generation;
  capture->Clear();
  EXPECT_TRUE(Eventually([&] {
    return !capture->view()->clearing && capture->view()->generation == generation + 1;
  })) << "without waiting for the read";
  gate->Release();
  EXPECT_EQ(started->Wait(), std::optional<bool>(true));
  EXPECT_EQ(capture->phase(), CapturePhase::kRunning);
  EXPECT_TRUE(capture->Stop());
}

TEST_F(CaptureOpenKeysTest, AReadThatFailsIsOneWarnAndTheCaptureRuns) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->layout = QueryOf().layout();
  backend->read_keys = [source = backend->manifest_source]() -> OpenKeys {
    EXPECT_TRUE(source->Deliver(OwnQuery()));
    throw std::runtime_error("mock failure");
  };
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  EXPECT_EQ(capture->phase(), CapturePhase::kRunning);
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(log_.Count(L"WARN open registry keys"), 1U);
  EXPECT_EQ(log_.Count(L"INFO open registry keys: none named, the read gave none"), 1U);
  EXPECT_EQ(capture->view()->events, 0U) << "the read's own";
}

TEST_F(CaptureOpenKeysTest, AKeyOfTheReadIsNamedInItsRowsAndTheReadsOwnHaveNone) {
  std::unique_ptr<FakeBackend> backend = KeyBackend();
  backend->read_keys = [read = backend->read_keys, source = backend->manifest_source] {
    EXPECT_TRUE(source->Deliver(OwnQuery()));
    return read();
  };
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  PassTheWindow();
  EXPECT_EQ(Paths(*capture), Named());
  EXPECT_EQ(log_.Count(L"INFO open registry keys: 1 of 1 named"), 1U);
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(Paths(*capture), Named());
  EXPECT_EQ(log_.Count(L"INFO open registry keys"), 1U);
}

TEST_F(CaptureOpenKeysTest, AStopInsideTheWindowNamesTheKeys) {
  const std::unique_ptr<Capture> capture = Make(KeyBackend());
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(Paths(*capture), Named());
}

TEST_F(CaptureOpenKeysTest, ALossTheStopReportsLeavesTheKeysUnnamed) {
  std::unique_ptr<FakeBackend> backend = KeyBackend();
  backend->faults.lost_at_stop = 1;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(Paths(*capture), Unnamed());
  EXPECT_EQ(log_.Count(L"INFO open registry keys: none named, events were lost"), 1U);
}

// The sessions count a loss only after the window: a count read before it does not do.
TEST_F(CaptureOpenKeysTest, ALossCountedAfterTheReadLeavesTheKeysUnnamed) {
  std::unique_ptr<FakeBackend> backend = KeyBackend();
  backend->faults.lost_now = [now = now_] { return now->load() < kRead + kWindowMs ? 0U : 1U; };
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  PassTheWindow();
  EXPECT_EQ(Paths(*capture), Unnamed());
  EXPECT_EQ(log_.Count(L"INFO open registry keys: none named, events were lost"), 1U);
  EXPECT_TRUE(capture->Stop());
}

TEST_F(CaptureOpenKeysTest, ASessionThatEndedLeavesTheKeysUnnamed) {
  std::unique_ptr<FakeBackend> backend = KeyBackend();
  const std::shared_ptr<test::FakeSource> source = backend->manifest_source;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  source->End(Error::Win32(test::kErrorCancelled, L"ProcessTrace"));
  ASSERT_TRUE(Eventually([&] { return capture->phase() == CapturePhase::kEnded; }));
  PassTheWindow();
  EXPECT_EQ(Paths(*capture), Unnamed());
  EXPECT_EQ(log_.Count(L"INFO open registry keys: none named, a session ended"), 1U);
  static_cast<void>(capture->Stop());
}

TEST_F(CaptureOpenKeysTest, AStopThatDidNotDrainLeavesTheKeysUnnamed) {
  std::unique_ptr<FakeBackend> backend = WithKey(OutlivingBackend());
  const std::vector<std::shared_ptr<test::FakeSource>> sources{backend->manifest_source,
                                                               backend->kernel_source};
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  CaptureOptions options = test::SmallOptions();
  options.stop_bound = std::chrono::seconds(3);
  ASSERT_TRUE(capture->Start(options, StoreLimits{}, {}).has_value());
  EXPECT_FALSE(capture->Stop());
  EXPECT_EQ(Paths(*capture), Unnamed());
  EXPECT_EQ(log_.Count(L"INFO open registry keys: none named, the stop"), 1U);
  for (const std::shared_ptr<test::FakeSource>& source : sources) {
    source->Drain();
  }
}

// The consumers can drain for seconds: the rows do not wait for the end of it.
TEST_F(CaptureOpenKeysTest, AStopThatDrainsStoresTheRowsOnceTheWindowPassed) {
  std::unique_ptr<FakeBackend> backend = WithKey(OutlivingBackend());
  const std::vector<std::shared_ptr<test::FakeSource>> sources{backend->manifest_source,
                                                               backend->kernel_source};
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  CaptureOptions options = test::SmallOptions();
  options.stop_bound = test::kHeld;
  ASSERT_TRUE(capture->Start(options, StoreLimits{}, {}).has_value());
  const auto stopped = std::make_shared<StopResult>();
  static_cast<void>(workers_.Submit(
      workers::Pool::kIo, L"capture stop",
      [&capture, stopped](const std::stop_token& /*stop*/) { stopped->Set(capture->Stop()); }));
  ASSERT_TRUE(calls_->Came(L"stop kernel"));
  PassTheWindow();
  EXPECT_EQ(Paths(*capture), Named());
  EXPECT_EQ(capture->phase(), CapturePhase::kStopping);
  for (const std::shared_ptr<test::FakeSource>& source : sources) {
    source->Drain();
  }
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(true));
}

// The clock is the first call of each turn: a throw there is a merge that failed.
TEST_F(CaptureOpenKeysTest, AMergeThatFailsDuringTheReadEndsTheStartWithItsError) {
  constexpr std::uint32_t kErrorOutOfMemory = 14;
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->keys_wait_for_stop = true;
  Capture capture(workers_, log_, std::move(backend),
                  CaptureEnvironment{.clock = [] { return native::PerformanceClock{}; },
                                     .now = []() -> std::int64_t { throw std::bad_alloc(); },
                                     .read_command_line = {}});
  const Result<void> started = capture.Start(test::SmallOptions(), StoreLimits{}, {});
  ASSERT_FALSE(started.has_value());
  EXPECT_EQ(started.error().code(), kErrorOutOfMemory);
  EXPECT_EQ(capture.phase(), CapturePhase::kStopped);
  EXPECT_TRUE(capture.view()->reason.starts_with(L"the merge failed"));
}

}  // namespace
}  // namespace qi::capture
