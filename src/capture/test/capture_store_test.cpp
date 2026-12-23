// The Capture's store and memory: a Clear at each moment, where a replaced store is freed, what the
// view counts beside the store, what the sessions keep of released channels, and a stop's bound
// beside a merge that does not end or runs out of time.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

#include "fake_capture_backend.h"
#include "merge_rig.h"
#include "qi/capture/capture.h"
#include "qi/capture/capture_sessions.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/event_store.h"
#include "qi/capture/losses.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/record_channel.h"
#include "qi/common/error.h"
#include "qi/etw/classic_events.h"
#include "qi/native/etw_calls.h"
#include "qi/native/performance_clock.h"
#include "qi/workers/workers.h"
#include "synthetic_events.h"

namespace qi::capture {
namespace {

using test::FakeBackend;

// A generous bound for an effect of another thread; only a defect reaches it.
constexpr std::chrono::seconds kEffect{30};
constexpr std::int64_t kNow = 10'000;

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

// Holds the merge thread at its next look at the clock once `when` is true, until released.
struct Gate {
  std::atomic<bool> held{false};
  std::atomic<bool> release{false};
  std::function<bool()> when;
  std::atomic<bool> armed{false};  // Set once `when` is.
};

class CaptureStoreTest : public test::CaptureFixture {
 public:
  // A clock that stands at kNow and holds the merge thread at `gate`.
  [[nodiscard]] static CaptureEnvironment Environment(const std::shared_ptr<Gate>& gate) {
    return {.clock =
                [] {
                  constexpr std::int64_t kMilliseconds = 1000;
                  return native::PerformanceClock{
                      .frequency = kMilliseconds, .counter = kNow, .system_time = 1};
                },
            .now =
                [gate, test = std::this_thread::get_id()] {
                  if (std::this_thread::get_id() != test && gate->armed.load() && gate->when()) {
                    gate->held.store(true);
                    EXPECT_TRUE(Eventually([&] { return gate->release.load(); }));
                  }
                  return kNow;
                },
            .read_command_line = {}};
  }
  [[nodiscard]] static Result<void> Start(Capture& capture, const CaptureOptions& options) {
    return capture.Start(options, StoreLimits{}, std::stop_token());
  }
  [[nodiscard]] std::shared_ptr<test::StopResult> StopOnAWorker(Capture& capture) {
    auto stopped = std::make_shared<test::StopResult>();
    static_cast<void>(workers_.Submit(
        workers::Pool::kIo, L"capture stop",
        [&capture, stopped](const std::stop_token& /*stop*/) { stopped->Set(capture.Stop()); }));
    return stopped;
  }
};

// Map events at kNow, which the merge holds until the stop.
void DeliverAtStop(FakeBackend& backend, int count, const std::function<void()>& delivered = {}) {
  backend.kernel_source->DeliverAtStop([count, delivered](native::EtwEventSink& sink) {
    test::EventBuilder built;
    built.Pointer(L"ViewBase", 0)
        .Pointer(L"FileKey", test::kKey)
        .Pointer(L"MiscInfo", 0)
        .Pointer(L"ViewSize", 1)
        .U64(L"ByteOffset", 0)
        .U32(L"ProcessId", test::kPid);
    native::EtwEvent event = built.Classic(etw::kFileIoClass, etw::file_io::kMapFile);
    event.timestamp = kNow;
    for (int i = 0; i < count; ++i) {
      sink.OnEvent(event);
    }
    if (delivered) {
      delivered();
    }
  });
}

// A Clear shows as pending until the merge has the new store, also when a second one comes while
// the merge does the first.
TEST_F(CaptureStoreTest, AClearIsPendingUntilTheMergeHasDoneIt) {
  const auto gate = std::make_shared<Gate>();
  gate->when = [] { return true; };
  Capture capture(workers_, log_, Backend(), Environment(gate));
  ASSERT_TRUE(Start(capture, test::SmallOptions()).has_value());
  EXPECT_FALSE(capture.view()->clearing);
  gate->armed.store(true);
  ASSERT_TRUE(Eventually([&] { return gate->held.load(); }));
  for (int clear = 0; clear < 2; ++clear) {
    capture.Clear();
    EXPECT_TRUE(capture.view()->clearing);
    EXPECT_EQ(capture.view()->generation, 1U);
  }
  gate->release.store(true);
  EXPECT_TRUE(Eventually([&] { return !capture.view()->clearing; }));
  EXPECT_EQ(capture.view()->generation, 2U);
  EXPECT_TRUE(capture.Stop());
  capture.Clear();
  EXPECT_FALSE(capture.view()->clearing) << "a stopped capture's is done at once";
}

// The rows are stored and the merge looks at no more orders.
TEST_F(CaptureStoreTest, AClearDuringTheMergesLastTurnEmptiesTheStore) {
  constexpr int kDelivered = 5;
  const auto gate = std::make_shared<Gate>();
  std::unique_ptr<FakeBackend> backend = Backend();
  DeliverAtStop(*backend, kDelivered);
  Capture capture(workers_, log_, std::move(backend), Environment(gate));
  CaptureOptions options = test::SmallOptions();
  options.stop_bound = test::kHeld;
  ASSERT_TRUE(Start(capture, options).has_value());
  gate->when = [&capture] { return capture.view()->store->View().end() != 0; };
  gate->armed.store(true);
  const std::shared_ptr<test::StopResult> stopped = StopOnAWorker(capture);
  ASSERT_TRUE(Eventually([&] { return gate->held.load(); }));
  EXPECT_EQ(capture.view()->store->Stored(), static_cast<std::uint64_t>(kDelivered));
  capture.Clear();
  gate->release.store(true);
  EXPECT_EQ(stopped->Wait(), std::optional(true));
  EXPECT_EQ(capture.view()->generation, 2U);
  EXPECT_EQ(capture.view()->events, 0U);
  EXPECT_EQ(capture.view()->store->View().end(), 0U);
}

// A store can be as large as its limit: no thread but the pool's frees one.
TEST_F(CaptureStoreTest, AReplacedStoreIsFreedOnTheIoPool) {
  workers::Workers workers({.io_threads = 1}, log_);
  const auto open = std::make_shared<std::atomic<bool>>(false);
  Capture capture(workers, log_, Backend(), Environment(std::make_shared<Gate>()));
  ASSERT_TRUE(Start(capture, test::SmallOptions()).has_value());
  const std::weak_ptr<const EventStore> first = capture.view()->store;
  static_cast<void>(
      workers.Submit(workers::Pool::kIo, L"hold", [open](const std::stop_token& /*stop*/) {
        EXPECT_TRUE(Eventually([&] { return open->load(); }));
      }));
  capture.Clear();
  EXPECT_TRUE(Eventually([&] { return capture.view()->generation == 2; }));
  EXPECT_TRUE(capture.Stop());
  EXPECT_FALSE(first.expired()) << "freed by the merge";
  const std::weak_ptr<const EventStore> second = capture.view()->store;
  capture.Clear();
  EXPECT_FALSE(second.expired()) << "freed by the caller of Clear";
  const std::weak_ptr<const EventStore> third = capture.view()->store;
  ASSERT_TRUE(Start(capture, test::SmallOptions()).has_value());
  EXPECT_FALSE(third.expired()) << "freed by the caller of Start";
  open->store(true);
  EXPECT_TRUE(Eventually([&] { return first.expired() && second.expired() && third.expired(); }));
  EXPECT_TRUE(capture.Stop());
  workers.Shutdown(workers::Trigger::kRunEnd);
}

TEST_F(CaptureStoreTest, TheViewCountsTheMemoryOutsideTheStore) {
  constexpr std::size_t kNameLength = 39;  // Of the backend's one open file.
  Capture capture(workers_, log_, Backend(), Environment(std::make_shared<Gate>()));
  const CaptureOptions options = test::SmallOptions();
  ASSERT_TRUE(Start(capture, options).has_value());
  EXPECT_TRUE(Eventually([&] { return capture.view()->merge_bytes.channels != 0; }));
  const MergeBytes running = capture.view()->merge_bytes;
  const std::size_t channel = (test::kSmall.records * sizeof(RawRecord)) + test::kSmall.bytes;
  EXPECT_EQ(running.channels, 2 * channel);
  EXPECT_GE(running.open_objects, kNameLength * sizeof(wchar_t));
  EXPECT_GE(running.names, kNameLength * sizeof(wchar_t));
  EXPECT_TRUE(capture.Stop());
  EXPECT_EQ(capture.view()->merge_bytes.Total(), 0U) << "all of it is freed";
}

// The sessions keep what the channels lost, and their first error, without the channels.
TEST_F(CaptureStoreTest, ReleasedChannelsAreFreedAndTheirLossesStay) {
  constexpr int kDelivered = 40;
  std::unique_ptr<FakeBackend> backend = Backend();
  DeliverAtStop(*backend, kDelivered);  // More than the small channel takes at once.
  CaptureSessions sessions(workers_, log_, std::move(backend));
  ASSERT_TRUE(sessions.Start(test::SmallOptions(), std::stop_token()).has_value());
  const std::weak_ptr<RecordChannel> manifest = sessions.manifest_channel();
  const std::weak_ptr<RecordChannel> kernel = sessions.kernel_channel();
  const std::weak_ptr<const OpenObjects> open = sessions.open_objects();
  EXPECT_TRUE(sessions.Stop());
  const LossCounts losses = sessions.PollLosses();
  EXPECT_EQ(losses.dropped, kDelivered - test::kSmall.records);
  EXPECT_FALSE(manifest.expired() || kernel.expired() || open.expired());
  for (int release = 0; release < 2; ++release) {
    sessions.ReleaseRecords();
    EXPECT_TRUE(manifest.expired() && kernel.expired() && open.expired());
    EXPECT_EQ(sessions.PollLosses(), losses) << release;
  }
  ASSERT_TRUE(sessions.Start(test::SmallOptions(), std::stop_token()).has_value());
  EXPECT_EQ(sessions.PollLosses().dropped, 0U) << "another capture's";
}

// The merge stops short of the stop's bound, so that what it left out is told and not its lateness.
// With the time gone it reads no more of the queue: none of the rows, all held until then, is
// stored. The merge is held until the queue is full, then a moment at each turn, so that the stop's
// order comes long before the queue ends.
TEST_F(CaptureStoreTest, AMergeThatRunsOutOfTimeTellsTheRowsItLeftOut) {
  constexpr std::chrono::milliseconds kBeforeTheBound{400};  // Past the merge's part of it.
  static constexpr std::chrono::milliseconds kTurn{100};
  constexpr int kDelivered = 200'000;  // 24 turns.
  CaptureOptions options = test::SmallOptions();
  options.kernel_channel.records = std::size_t{2} * kDelivered;
  options.stop_bound = test::kHeld;
  const auto queued = std::make_shared<std::atomic<bool>>(false);
  CaptureEnvironment environment = Environment(std::make_shared<Gate>());
  environment.now = [queued, test = std::this_thread::get_id()] {
    if (std::this_thread::get_id() != test) {
      EXPECT_TRUE(Eventually([&] { return queued->load(); }));
      std::this_thread::sleep_for(kTurn);
    }
    return kNow;
  };
  const auto began = std::chrono::steady_clock::now();
  environment.stop_clock = [began, late = began + options.stop_bound - kBeforeTheBound,
                            test = std::this_thread::get_id()] {
    return std::this_thread::get_id() == test ? began : late;
  };
  std::unique_ptr<FakeBackend> backend = Backend();
  DeliverAtStop(*backend, kDelivered, [queued] { queued->store(true); });
  Capture capture(workers_, log_, std::move(backend), std::move(environment));
  ASSERT_TRUE(Start(capture, options).has_value());
  EXPECT_FALSE(capture.Stop());
  EXPECT_EQ(capture.view()->dropped, 0U);
  EXPECT_EQ(capture.view()->events, 0U);
  EXPECT_EQ(capture.view()->reason, L"the stop's bound came before every row");
}

// The merge then ends incomplete too, and the stop's bound comes before its thread's end.
TEST_F(CaptureStoreTest, TheReasonACaptureEndedStandsOverWhatItsStopLeftOut) {
  constexpr int kDelivered = 40'000;  // More than a flush stores at once.
  constexpr std::chrono::milliseconds kShort{500};
  for (const bool held : {false, true}) {
    const auto gate = std::make_shared<Gate>();
    gate->when = [] { return true; };
    CaptureOptions options = test::SmallOptions();
    options.kernel_channel.records = std::size_t{2} * kDelivered;
    options.stop_bound = held ? kShort : std::chrono::milliseconds(test::kHeld);
    CaptureEnvironment environment = Environment(gate);
    environment.stop_clock = [began = std::chrono::steady_clock::now(), bound = options.stop_bound,
                              held, test = std::this_thread::get_id()] {
      if (held) {
        return std::chrono::steady_clock::now();
      }
      return std::this_thread::get_id() == test ? began : began + bound;
    };
    std::unique_ptr<FakeBackend> backend = Backend();
    DeliverAtStop(*backend, kDelivered);
    const auto source = backend->manifest_source;
    Capture capture(workers_, log_, std::move(backend), std::move(environment));
    ASSERT_TRUE(Start(capture, options).has_value());
    source->End(Error::Win32(test::kErrorBadLength, L"ProcessTrace(mock)"));
    ASSERT_TRUE(Eventually([&] { return capture.view()->phase == CapturePhase::kEnded; }));
    const std::wstring reason = capture.view()->reason;
    ASSERT_TRUE(reason.contains(L"ProcessTrace(mock)")) << reason;
    if (held) {
      gate->armed.store(true);
      ASSERT_TRUE(Eventually([&] { return gate->held.load(); }));
    }
    EXPECT_FALSE(capture.Stop());
    EXPECT_LT(capture.view()->events, std::uint64_t{kDelivered});
    EXPECT_EQ(capture.view()->reason, reason) << held;
    gate->release.store(true);
  }
}

// The time runs out after the queue was read, during the store of the rows the window held.
TEST_F(CaptureStoreTest, AMergeThatRunsOutOfTimeAtItsLastRowsTellsThatToo) {
  constexpr int kDelivered = 40'000;  // More than a flush stores at once.
  CaptureOptions options = test::SmallOptions();
  options.kernel_channel.records = std::size_t{2} * kDelivered;
  options.stop_bound = test::kHeld;
  CaptureEnvironment environment = Environment(std::make_shared<Gate>());
  const auto store = std::make_shared<std::shared_ptr<const EventStore>>();
  environment.stop_clock = [store, began = std::chrono::steady_clock::now(),
                            bound = options.stop_bound, test = std::this_thread::get_id()] {
    const bool flushed = std::this_thread::get_id() != test && (*store)->Stored() != 0;
    return flushed ? began + bound : began;
  };
  std::unique_ptr<FakeBackend> backend = Backend();
  DeliverAtStop(*backend, kDelivered);
  Capture capture(workers_, log_, std::move(backend), std::move(environment));
  ASSERT_TRUE(Start(capture, options).has_value());
  *store = capture.view()->store;  // Read by the merge from the stop's order on.
  EXPECT_FALSE(capture.Stop());
  EXPECT_GT(capture.view()->events, 0U);
  EXPECT_LT(capture.view()->events, std::uint64_t{kDelivered});
  EXPECT_EQ(capture.view()->reason, L"the stop's bound came before every row");
}

TEST_F(CaptureStoreTest, AStopEndsInItsBoundBesideAMergeThatDoesNot) {
  constexpr std::chrono::milliseconds kStopBound{5000};
  constexpr std::chrono::milliseconds kSlack{450};  // Under the merge's own part of the bound.
  const auto gate = std::make_shared<Gate>();
  gate->when = [] { return true; };
  Capture capture(workers_, log_, Backend(), Environment(gate));
  CaptureOptions options = test::SmallOptions();
  options.stop_bound = kStopBound;
  ASSERT_TRUE(Start(capture, options).has_value());
  gate->armed.store(true);
  ASSERT_TRUE(Eventually([&] { return gate->held.load(); }));
  const auto begin = std::chrono::steady_clock::now();
  EXPECT_FALSE(capture.Stop());
  EXPECT_LT(std::chrono::steady_clock::now() - begin, kStopBound + kSlack);
  EXPECT_EQ(capture.view()->reason, L"the merge did not end in time");
  gate->release.store(true);
}

// That merge takes no more orders: a Clear before the stop is done by the stop, one after it at
// once, and neither again when the merge ends.
TEST_F(CaptureStoreTest, AClearBesideAMergeThatOutlivesTheStopIsNotPending) {
  constexpr std::chrono::milliseconds kStopBound{200};
  const auto gate = std::make_shared<Gate>();
  gate->when = [] { return true; };
  Capture capture(workers_, log_, Backend(), Environment(gate));
  CaptureOptions options = test::SmallOptions();
  options.stop_bound = kStopBound;
  ASSERT_TRUE(Start(capture, options).has_value());
  ASSERT_TRUE(Eventually([&] { return capture.view()->merge_bytes.Total() != 0; }));
  gate->armed.store(true);
  ASSERT_TRUE(Eventually([&] { return gate->held.load(); }));
  std::shared_ptr<const EventStore> store = capture.view()->store;
  capture.Clear();
  ASSERT_TRUE(capture.view()->clearing);
  EXPECT_FALSE(capture.Stop());
  EXPECT_FALSE(capture.view()->clearing);
  EXPECT_NE(std::exchange(store, capture.view()->store), capture.view()->store);
  capture.Clear();
  EXPECT_FALSE(capture.view()->clearing);
  EXPECT_NE(std::exchange(store, capture.view()->store), capture.view()->store);
  EXPECT_NE(capture.view()->merge_bytes.Total(), 0U) << "the merge still runs";
  gate->release.store(true);
  EXPECT_TRUE(Eventually([&] { return capture.view()->merge_bytes.Total() == 0; }));
  EXPECT_EQ(capture.view()->store, store);
  EXPECT_FALSE(capture.view()->clearing);
}

}  // namespace
}  // namespace qi::capture
