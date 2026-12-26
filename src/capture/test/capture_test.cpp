// The Capture over a fake backend: its threads, a start's and a stop's ends, the view, and a merge
// that fails.

#include "qi/capture/capture.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "fake_capture_backend.h"
#include "merge_rig.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/native/etw_calls.h"
#include "qi/native/performance_clock.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"
#include "synthetic_events.h"

namespace qi::capture {
namespace {

using namespace std::chrono_literals;
using test::FakeBackend;
using test::kBound;

// A generous bound for an effect of another thread; only a defect reaches it.
constexpr std::chrono::seconds kEffect{30};
// The stop bound of a stop that stores a long queue: a loaded sanitizer run took over 30 s.
constexpr std::chrono::minutes kStopHangGuard{5};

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

class CaptureTest : public test::CaptureFixture {
 public:
  // A clock the test sets, in milliseconds.
  [[nodiscard]] CaptureEnvironment Environment() {
    return {.clock =
                [this] {
                  constexpr std::int64_t kMilliseconds = 1000;
                  return native::PerformanceClock{
                      .frequency = kMilliseconds, .counter = now_->load(), .system_time = 1};
                },
            .now = [now = now_] { return now->load(); },
            .read_command_line = {}};
  }
  [[nodiscard]] std::unique_ptr<Capture> Make(std::unique_ptr<FakeBackend> backend) {
    return std::make_unique<Capture>(workers_, log_, std::move(backend), Environment());
  }
  [[nodiscard]] static Result<void> Start(Capture& capture,
                                          CaptureOptions options = test::SmallOptions()) {
    return capture.Start(options, StoreLimits{}, std::stop_token());
  }
  void StopOnAWorker(Capture& capture, const std::shared_ptr<test::StopResult>& stopped) {
    static_cast<void>(workers_.Submit(
        workers::Pool::kIo, L"capture stop",
        [&capture, stopped](const std::stop_token& /*stop*/) { stopped->Set(capture.Stop()); }));
  }

  std::shared_ptr<std::atomic<std::int64_t>> now_ =
      std::make_shared<std::atomic<std::int64_t>>(10'000);
};

TEST_F(CaptureTest, AStartRunsBothThreadsAndAStopEndsThem) {
  const std::unique_ptr<Capture> capture = Make(Backend());
  EXPECT_EQ(capture->phase(), CapturePhase::kStopped);
  EXPECT_EQ(capture->view()->store, nullptr);
  ASSERT_TRUE(Start(*capture).has_value());
  EXPECT_EQ(capture->phase(), CapturePhase::kRunning);
  EXPECT_EQ(capture->view()->generation, 1U);
  ASSERT_NE(capture->view()->store, nullptr);
  EXPECT_EQ(test::ThreadsBecome(
                {L"qi-capture-flush", L"qi-capture-merge", L"qi-etw-kernel", L"qi-etw-manifest"})
                .size(),
            4U);
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(capture->phase(), CapturePhase::kStopped);
  EXPECT_TRUE(capture->view()->complete);
  EXPECT_EQ(capture->view()->reason, L"");
  EXPECT_EQ(test::ThreadsBecome({}), std::vector<std::wstring>{});
  EXPECT_TRUE(capture->Stop()) << "a stop of a stopped capture has the last result";
}

TEST_F(CaptureTest, BothSessionsAreFlushedWhileItRuns) {
  const std::unique_ptr<Capture> capture = Make(Backend());
  ASSERT_TRUE(Start(*capture).has_value());
  EXPECT_TRUE(Eventually([this] {
    const std::vector<std::wstring> calls = calls_->Taken();
    return test::CountOf(calls, L"flush capture") >= 3 &&
           test::CountOf(calls, L"flush kernel") >= 3;
  }));
  EXPECT_TRUE(capture->Stop());
}

TEST_F(CaptureTest, TheViewHasTheSessionsLossesWhileItRunsAndThoseOfTheStop) {
  constexpr std::uint32_t kAtStop = 5;
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->faults.lost = 1;
  backend->faults.lost_at_stop = kAtStop;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(Start(*capture).has_value());
  EXPECT_TRUE(Eventually([&] { return capture->view()->losses.events_lost == 2; }))
      << "one from each session";
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(capture->view()->losses.events_lost, 2 * kAtStop);
}

TEST_F(CaptureTest, TheCostlyOptionIsOnOrSaysWhyNot) {
  CaptureOptions options = test::SmallOptions();
  options.filter_operations = true;
  const std::unique_ptr<Capture> with = Make(Backend());
  ASSERT_TRUE(Start(*with, options).has_value());
  EXPECT_TRUE(with->view()->filter.on);
  EXPECT_TRUE(with->Stop());
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->faults.filter = Error::Win32(test::kErrorBadLength, L"TraceSetInformation");
  const std::unique_ptr<Capture> without = Make(std::move(backend));
  for (int start = 0; start < 2; ++start) {
    ASSERT_TRUE(Start(*without, options).has_value());
    EXPECT_FALSE(without->view()->filter.on);
    EXPECT_TRUE(
        without->view()->filter.unavailable.starts_with(L"unavailable on this Windows build"));
    EXPECT_TRUE(without->Stop());
  }
  EXPECT_EQ(test::CountOf(calls_->Taken(), L"filter kernel"), 2U) << "one probe per object";
  EXPECT_EQ(log_.Count(L"WARN"), 1U);
}

// The flush thread can still be ending when the stop returns.
TEST_F(CaptureTest, AStartRightAfterAStopRuns) {
  constexpr int kStarts = 100;
  const std::unique_ptr<Capture> capture = Make(Backend());
  for (int start = 0; start < kStarts; ++start) {
    ASSERT_TRUE(Start(*capture).has_value()) << start;
    ASSERT_TRUE(capture->Stop()) << start;
  }
}

TEST_F(CaptureTest, AStopDuringTheStartsSnapshotCancelsIt) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->wait_for_stop = true;
  const auto reading = backend->reading;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  const auto stopped = std::make_shared<test::StopResult>();
  static_cast<void>(workers_.Submit(workers::Pool::kIo, L"stop", [&](const std::stop_token&) {
    static_cast<void>(Eventually([&] { return reading->load(); }));
    stopped->Set(capture->Stop());
  }));
  const Result<void> started = Start(*capture);
  ASSERT_FALSE(started.has_value());
  EXPECT_EQ(started.error().code(), test::kErrorCancelled);
  EXPECT_TRUE(stopped->Wait().has_value());
  EXPECT_EQ(capture->phase(), CapturePhase::kStopped);
  EXPECT_NE(capture->view()->reason, L"");
}

TEST_F(CaptureTest, AFailedStartLeavesItStoppedWithTheReasonAndCanStartAgain) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->fail_kernel = true;
  FakeBackend* fake = backend.get();
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  EXPECT_FALSE(Start(*capture).has_value());
  EXPECT_EQ(capture->phase(), CapturePhase::kStopped);
  EXPECT_NE(capture->view()->reason, L"");
  fake->fail_kernel = false;
  ASSERT_TRUE(Start(*capture).has_value());
  EXPECT_FALSE(Start(*capture).has_value()) << "a second start of a running capture";
  EXPECT_EQ(capture->view()->reason, L"");
  EXPECT_TRUE(capture->Stop());
}

TEST_F(CaptureTest, ASessionThatEndsByItselfShowsUntilTheStop) {
  std::unique_ptr<FakeBackend> backend = Backend();
  const auto source = backend->manifest_source;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(Start(*capture).has_value());
  source->End(Error::Win32(test::kErrorBadLength, L"ProcessTrace"));
  EXPECT_TRUE(Eventually([&] { return capture->view()->phase == CapturePhase::kEnded; }));
  EXPECT_TRUE(capture->view()->reason.contains(L"ProcessTrace")) << capture->view()->reason;
  EXPECT_FALSE(capture->Stop()) << "its last buffers were lost";
  EXPECT_EQ(capture->phase(), CapturePhase::kStopped);
  EXPECT_TRUE(capture->view()->ended);
  EXPECT_FALSE(capture->view()->complete);
}

TEST_F(CaptureTest, OpenObjectsWhoseNameWasGivenUpAreCountedAndLoggedOnceAStart) {
  constexpr std::size_t kGivenUp = 13;
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->open_objects.given_up = kGivenUp;
  backend->open_objects.not_queried = 4;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(Start(*capture).has_value());
  EXPECT_EQ(capture->view()->open_names_given_up, kGivenUp);
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(log_.Count(L"INFO open files: 13 name queries given up after 50 ms, 4 more handles"),
            1U);
}

// The clock is the first call of each turn: a throw there is a merge that failed.
TEST_F(CaptureTest, AMergeThatFailsStopsTheSessionsAndNeverReadsRunning) {
  CaptureEnvironment environment = Environment();
  const auto fail = std::make_shared<std::atomic<bool>>(false);
  environment.now = [fail, now = now_]() -> std::int64_t {
    if (fail->load()) {
      throw std::bad_alloc();
    }
    return now->load();
  };
  Capture capture(workers_, log_, Backend(), environment);
  ASSERT_TRUE(Start(capture).has_value());
  fail->store(true);
  EXPECT_TRUE(Eventually([&] { return capture.view()->phase == CapturePhase::kFailed; }));
  EXPECT_EQ(capture.phase(), CapturePhase::kFailed);
  EXPECT_TRUE(capture.view()->reason.starts_with(L"the merge failed"));
  EXPECT_TRUE(Eventually([this] {
    const std::vector<std::wstring> calls = calls_->Taken();
    return test::CountOf(calls, L"stop capture") == 1 && test::CountOf(calls, L"stop kernel") == 1;
  }));
  EXPECT_EQ(test::ThreadsBecome({}), std::vector<std::wstring>{});
  EXPECT_EQ(log_.Count(L"ERROR"), 1U);
  EXPECT_FALSE(capture.Stop());
  EXPECT_EQ(capture.phase(), CapturePhase::kStopped);
  EXPECT_TRUE(capture.view()->ended);
  fail->store(false);
  ASSERT_TRUE(Start(capture).has_value()) << "it starts again";
  EXPECT_FALSE(capture.view()->ended);
  EXPECT_TRUE(capture.view()->complete);
  EXPECT_TRUE(capture.Stop());
}

TEST_F(CaptureTest, ConsumersThatDoNotDrainLeaveTheStopIncompleteInItsBound) {
  const std::unique_ptr<Capture> capture = Make(OutlivingBackend());
  CaptureOptions options = test::SmallOptions();
  constexpr std::chrono::milliseconds kStopBound{200};
  options.stop_bound = kStopBound;
  ASSERT_TRUE(Start(*capture, options).has_value());
  EXPECT_FALSE(capture->Stop());
  EXPECT_EQ(capture->phase(), CapturePhase::kStopped);
  EXPECT_FALSE(capture->view()->complete);
  EXPECT_FALSE(capture->view()->ended);
  EXPECT_NE(capture->view()->reason, L"");
}

// A capture whose kernel session delivers `delivered` map events at its stop, while the merge
// stands at its clock.
struct FullStop {
  std::uint64_t delivered = 0;
  ChannelLimits channel{};
};

[[nodiscard]] std::shared_ptr<const CaptureView> StopFull(CaptureTest& test, const FullStop& stop) {
  constexpr std::uint64_t kViewBase = 0x10000;
  constexpr std::uint64_t kViewBytes = 0x1000;
  std::unique_ptr<FakeBackend> backend = test.Backend();
  const auto delivered = std::make_shared<std::atomic<bool>>(false);
  backend->kernel_source->DeliverAtStop(
      [delivered, count = stop.delivered](native::EtwEventSink& sink) {
        test::EventBuilder built;
        built.Pointer(L"ViewBase", kViewBase)
            .Pointer(L"FileKey", test::kKey)
            .Pointer(L"MiscInfo", 0)
            .Pointer(L"ViewSize", kViewBytes)
            .U64(L"ByteOffset", 0)
            .U32(L"ProcessId", test::kPid);
        const native::EtwEvent event = built.Classic(etw::kFileIoClass, etw::file_io::kMapFile);
        for (std::uint64_t i = 0; i < count; ++i) {
          sink.OnEvent(event);
        }
        delivered->store(true);
      });
  const auto hold = std::make_shared<std::atomic<bool>>(false);
  const auto held = std::make_shared<std::atomic<bool>>(false);
  CaptureEnvironment environment = test.Environment();
  environment.now = [hold, held, delivered, now = test.now_] {
    if (hold->load()) {
      held->store(true);
      EXPECT_TRUE(Eventually([&] { return delivered->load(); }));
    }
    return now->load();
  };
  Capture capture(test.workers_, test.log_, std::move(backend), environment);
  CaptureOptions options = test::SmallOptions();
  options.kernel_channel = stop.channel;
  options.stop_bound = kStopHangGuard;
  EXPECT_TRUE(CaptureTest::Start(capture, options).has_value());
  hold->store(true);
  EXPECT_TRUE(Eventually([&] { return held->load(); }));
  EXPECT_TRUE(capture.Stop()) << capture.view()->reason;
  return capture.view();
}

// What the queue holds is stored, and the rest is the last row's count.
TEST_F(CaptureTest, AStopDuringAFullQueueStoresTheQueueAndTheTrailingGap) {
  constexpr std::uint64_t kDelivered = 1000;
  const std::shared_ptr<const CaptureView> view =
      StopFull(*this, {.delivered = kDelivered, .channel = test::kSmall});
  EXPECT_EQ(view->events, test::kSmall.records);
  EXPECT_EQ(view->dropped, kDelivered - test::kSmall.records);
  EXPECT_EQ(view->merge.held, 0U);
  const std::vector<test::Row> rows = test::RowsOf(*view->store);
  ASSERT_EQ(rows.size(), test::kSmall.records + 1);
  EXPECT_EQ(rows.front().event.kind, EventKind::kFileMap);
  EXPECT_EQ(rows.back().event.kind, EventKind::kDropped);
  EXPECT_EQ(rows.back().event.value, kDelivered - test::kSmall.records);
}

// More than the merge takes in one turn.
TEST_F(CaptureTest, AStopStoresAQueueOfSeveralTurns) {
  constexpr std::uint64_t kDelivered = 250'000;
  const std::shared_ptr<const CaptureView> view =
      StopFull(*this, {.delivered = kDelivered, .channel = kManifestChannelLimits});
  EXPECT_EQ(view->events, kDelivered);
  EXPECT_EQ(view->dropped, 0U);
  EXPECT_TRUE(view->complete);
}

TEST_F(CaptureTest, ASecondStopHasTheFirstOnesResult) {
  std::unique_ptr<FakeBackend> backend = OutlivingBackend();
  const auto manifest = backend->manifest_source;
  const auto kernel = backend->kernel_source;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  CaptureOptions options = test::SmallOptions();
  options.stop_bound = test::kHeld;
  ASSERT_TRUE(Start(*capture, options).has_value());
  const auto first = std::make_shared<test::StopResult>();
  const auto second = std::make_shared<test::StopResult>();
  StopOnAWorker(*capture, first);
  ASSERT_TRUE(Eventually([&] { return capture->phase() == CapturePhase::kStopping; }));
  StopOnAWorker(*capture, second);
  manifest->Drain();
  kernel->Drain();
  EXPECT_EQ(first->Wait(), std::optional(true));
  EXPECT_EQ(second->Wait(), std::optional(true));
}

TEST_F(CaptureTest, AClearTakesANewStoreRunningOrStopped) {
  const std::unique_ptr<Capture> capture = Make(Backend());
  capture->Clear();
  EXPECT_EQ(capture->view()->store, nullptr) << "nothing to clear";
  ASSERT_TRUE(Start(*capture).has_value());
  const std::shared_ptr<const CaptureView> before = capture->view();
  capture->Clear();
  EXPECT_TRUE(Eventually([&] { return capture->view()->generation == 2; }));
  EXPECT_NE(capture->view()->store, before->store);
  EXPECT_TRUE(capture->Stop());
  const std::shared_ptr<const CaptureView> stopped = capture->view();
  capture->Clear();
  EXPECT_EQ(capture->view()->generation, 3U);
  EXPECT_NE(capture->view()->store, stopped->store);
}

// The stop's own bound is longer than the shutdown's: the shutdown closes the traces the stop waits
// for, and both end within the join bound.
TEST_F(CaptureTest, AShutdownDuringAStopKeepsItsOwnBound) {
  EXPECT_GT(kDefaultStopBound, workers::kDefaultJoinBound);
  const std::unique_ptr<Capture> capture = Make(OutlivingBackend());
  CaptureOptions options = test::SmallOptions();
  options.stop_bound = test::kHeld;
  ASSERT_TRUE(Start(*capture, options).has_value());
  const auto stopped = std::make_shared<test::StopResult>();
  StopOnAWorker(*capture, stopped);
  ASSERT_TRUE(Eventually([&] { return capture->phase() == CapturePhase::kStopping; }));
  const auto begin = std::chrono::steady_clock::now();
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_LT(std::chrono::steady_clock::now() - begin, workers::kDefaultJoinBound);
  EXPECT_EQ(stopped->Wait(), std::optional(false)) << "the last buffers were not delivered";
  EXPECT_EQ(log_.Count(L"still running"), 0U);
  EXPECT_EQ(capture->phase(), CapturePhase::kStopped);
}

TEST_F(CaptureTest, TheShutdownEndsARunningCapture) {
  const std::unique_ptr<Capture> capture = Make(Backend());
  ASSERT_TRUE(Start(*capture).has_value());
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_EQ(capture->phase(), CapturePhase::kStopped);
  EXPECT_FALSE(capture->view()->complete);
  EXPECT_FALSE(capture->Stop());
  EXPECT_FALSE(Start(*capture).has_value()) << "no thread starts any more";
  EXPECT_EQ(capture->phase(), CapturePhase::kStopped);
}

// Workers skips a task whose thread first runs past shutdown step 2; the hook holds the threads.
TEST_F(CaptureTest, AShutdownBeforeTheMergesFirstTurnEndsTheCapture) {
  const auto open = std::make_shared<std::atomic<bool>>(false);
  workers::Workers workers(
      {.before_dedicated_task = [open] { EXPECT_TRUE(Eventually([&] { return open->load(); })); }},
      log_);
  workers.AddShutdownStep(workers::Phase::kCancel, L"open", [open] { open->store(true); });
  Capture capture(workers, log_, Backend(), Environment());
  ASSERT_TRUE(Start(capture).has_value());
  workers.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_EQ(capture.phase(), CapturePhase::kStopped);
  EXPECT_FALSE(capture.view()->complete);
  EXPECT_NE(capture.view()->reason, L"");
}

TEST_F(CaptureTest, TheDestructorEndsARunningCapture) {
  {
    const std::unique_ptr<Capture> capture = Make(Backend());
    ASSERT_TRUE(Start(*capture).has_value());
  }
  const std::vector<std::wstring> calls = calls_->Taken();
  EXPECT_EQ(test::CountOf(calls, L"stop capture"), 1U);
  EXPECT_EQ(test::CountOf(calls, L"stop kernel"), 1U);
  EXPECT_EQ(test::ThreadsBecome({}), std::vector<std::wstring>{});
}

}  // namespace
}  // namespace qi::capture
