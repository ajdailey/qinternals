// A capture's start while it reads the open keys: the sessions deliver, and the rows wait.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "capture_open_keys_rig.h"
#include "fake_capture_backend.h"
#include "qi/capture/capture.h"
#include "qi/capture/event_store.h"
#include "qi/capture/open_objects.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"
#include "qi/native/performance_clock.h"

namespace qi::capture {
namespace {

using test::CaptureOpenKeysTest;
using test::DeliverEvent;
using test::Eventually;
using test::FakeBackend;
using test::kKeyName;
using test::kRead;
using test::kWindowMs;
using test::Named;
using test::QueryOf;
using test::Self;
using test::SnapshotGate;
using test::StopResult;
using test::Unnamed;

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
    EXPECT_TRUE(source->Deliver(
        [own = Self()](native::EtwEventSink& sink) { DeliverEvent(sink, {.caller = own}); }));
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
    EXPECT_TRUE(source->Deliver(
        [own = Self()](native::EtwEventSink& sink) { DeliverEvent(sink, {.caller = own}); }));
    return read();
  };
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  PassTheWindow();
  EXPECT_EQ(Paths(*capture), Named());
  EXPECT_EQ(log_.Count(L"INFO open registry keys: 1 of 1 named, 2 more could not be read"), 1U);
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(Paths(*capture), std::vector<std::wstring>(2, kKeyName));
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
  now_->store(kRead + kWindowMs);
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
