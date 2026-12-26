// The map-file rundown's run over a fake backend: it names the views its session delivers; what the
// session's stop, the events or the payloads report lost leaves the views with one WARN and the
// counts; a trace closed during the drain cancels the run; a stop that fails is made by name; and a
// consumer that fails ends the run with its error, at once before the first event and after the
// drain past it.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/consumer.h"
#include "qi/etw/map_file_rundown.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/native/etw_calls.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"
#include "rundown_events.h"

namespace qi::etw {
namespace {

using test::FileIo;
using test::Image;
using test::ImagePayload;
using test::kLowBase;
using test::kNamedKey;
using test::MapPayload;
using test::NamePayload;

constexpr std::chrono::seconds kBound{5};
constexpr std::uint32_t kErrorBadLength = 24;
constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::uint32_t kNoResult = 0xFFFFFFFF;
constexpr std::uint32_t kOtherPid = 700;

// When the fake consumer fails.
enum class Fails : std::uint8_t { kBeforeEvents, kAfterEvents };

// A source that delivers `events` to its sink, then returns once its session stops, with
// `fails_with` when set; or fails with it before any event.
class RundownSource final : public TraceSource {
 public:
  RundownSource(std::shared_ptr<native::EtwEventSink> sink, std::vector<native::EtwEvent> events,
                std::optional<Error> fails_with, Fails fails)
      : sink_(std::move(sink)),
        events_(std::move(events)),
        fails_with_(std::move(fails_with)),
        fails_(fails) {}

  Result<void> Process() override {
    if (fails_with_ && fails_ == Fails::kBeforeEvents) {
      return std::unexpected(*fails_with_);
    }
    for (const native::EtwEvent& event : events_) {
      sink_->OnEvent(event);
    }
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return ended_; });
    return fails_with_ ? Result<void>(std::unexpected(*fails_with_)) : Result<void>();
  }
  void Close() noexcept override { End(); }
  void End() noexcept {
    const std::scoped_lock lock(mutex_);
    ended_ = true;
    changed_.notify_all();
  }

 private:
  std::shared_ptr<native::EtwEventSink> sink_;
  std::vector<native::EtwEvent> events_;
  std::optional<Error> fails_with_;
  Fails fails_;
  std::mutex mutex_;
  std::condition_variable changed_;
  bool ended_ = false;
};

// What the fake backend was asked, and what its session's stop does.
struct BackendState {
  std::atomic<int> starts{0};
  std::atomic<int> stops{0};
  std::atomic<int> stops_by_name{0};      // By the session itself.
  std::optional<Error> consumer_fails{};  // The consumer's failure,
  Fails fails = Fails::kBeforeEvents;     // and when it comes.
  native::EtwLosses lost_at_stop{};
  std::optional<Error> stop_fails{};
  bool open_throws = false;    // The session's Open throws std::bad_alloc.
  bool outlives_stop = false;  // The stop does not end the consumer: only its trace's close does.
};

class RundownSession final : public TraceSession {
 public:
  RundownSession(std::shared_ptr<BackendState> state, std::vector<native::EtwEvent> events)
      : state_(std::move(state)), events_(std::move(events)) {}

  Result<std::shared_ptr<TraceSource>> Open(std::shared_ptr<native::EtwEventSink> sink) override {
    if (state_->open_throws) {
      throw std::bad_alloc();
    }
    source_ = std::make_shared<RundownSource>(std::move(sink), events_, state_->consumer_fails,
                                              state_->fails);
    return std::shared_ptr<TraceSource>(source_);
  }
  Result<std::optional<Error>> EnableProviders() override { return std::nullopt; }
  Result<void> Flush() override { return {}; }
  Result<void> EnableFilterEvents() override { return {}; }
  Result<native::EtwLosses> Losses() override { return native::EtwLosses{}; }
  Result<void> StopByName() override {
    state_->stops_by_name.fetch_add(1);
    return {};
  }
  Result<native::EtwLosses> Stop() override {
    if (source_ && !state_->outlives_stop) {
      source_->End();
    }
    state_->stops.fetch_add(1);
    if (state_->stop_fails) {
      return std::unexpected(*state_->stop_fails);
    }
    return state_->lost_at_stop;
  }

 private:
  std::shared_ptr<BackendState> state_;
  std::vector<native::EtwEvent> events_;
  std::shared_ptr<RundownSource> source_;
};

class RundownBackend final : public SessionBackend {
 public:
  RundownBackend(std::shared_ptr<BackendState> state, std::vector<native::EtwEvent> events)
      : state_(std::move(state)), events_(std::move(events)) {}

  bool Elevated() override { return true; }
  Result<std::unique_ptr<TraceSession>> Start(const SessionSpec& /*spec*/) override {
    state_->starts.fetch_add(1);
    return std::make_unique<RundownSession>(state_, events_);
  }
  Result<void> StopByName(const SessionSpec& /*spec*/) override { return {}; }

 private:
  std::shared_ptr<BackendState> state_;
  std::vector<native::EtwEvent> events_;
};

// A run on Workers over a fake session that delivers one view with its end and name events and an
// image event of another process.
class RundownRunTest : public ::testing::Test {
 public:
  [[nodiscard]] MapFileRundown::Run Run(std::vector<native::EtwEvent> events) {
    return MakeMapFileRundownRun(workers_, log_,
                                 std::make_unique<RundownBackend>(state_, std::move(events)));
  }
  [[nodiscard]] std::vector<native::EtwEvent> ViewAndName() const {
    return {FileIo(file_io::kMapFileRundownStart, map_), FileIo(file_io::kMapFileRundownEnd, map_),
            FileIo(file_io::kFileRundown, name_), Image(other_image_)};
  }
  [[nodiscard]] std::vector<native::EtwEvent> ViewOnly() const {
    return {FileIo(file_io::kMapFileRundownStart, map_)};
  }
  // The view's process and base, and no FileRundown event.
  [[nodiscard]] std::vector<native::EtwEvent> ViewAndImage() const {
    return {FileIo(file_io::kMapFileRundownStart, map_), FileIo(file_io::kMapFileRundownEnd, map_),
            Image(image_)};
  }
  // Waits for the run's session stop, or kBound.
  [[nodiscard]] bool SessionStops() const {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (state_->stops.load() == 0 && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    return state_->stops.load() != 0;
  }

  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  std::shared_ptr<BackendState> state_ = std::make_shared<BackendState>();
  std::vector<std::byte> map_ = MapPayload({.base = kLowBase, .key = kNamedKey});
  std::vector<std::byte> image_ =
      ImagePayload({.base = kLowBase}, L"\\Device\\HarddiskVolume9\\i.dll");
  std::vector<std::byte> other_image_ =
      ImagePayload({.base = kLowBase, .pid = kOtherPid}, L"\\Device\\HarddiskVolume9\\i.dll");
  std::vector<std::byte> name_ = NamePayload(kNamedKey, L"\\Device\\HarddiskVolume9\\v.dll");
};

TEST_F(RundownRunTest, TheRunNamesTheViewsTheSessionDelivers) {
  const Result<RundownViews> run = Run(ViewAndName())(std::stop_token());
  ASSERT_TRUE(run.has_value()) << run.error().ToString();
  ASSERT_EQ(run->views.size(), 1U);
  EXPECT_EQ(run->views.front().nt_path, L"\\Device\\HarddiskVolume9\\v.dll");
  EXPECT_TRUE(run->counts.Complete()) << ToText(run->counts);
  EXPECT_EQ(state_->starts.load(), 1);
  EXPECT_EQ(state_->stops.load(), 1);
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
}

// The stop's own losses make the run incomplete: its views stand, with one WARN holding the counts.
TEST_F(RundownRunTest, LossesTheStopReturnsAreReportedWithTheViews) {
  constexpr std::uint32_t kLost = 7;
  state_->lost_at_stop = {.events_lost = kLost, .real_time_buffers_lost = 2};
  const Result<RundownViews> run = Run(ViewAndName())(std::stop_token());
  ASSERT_TRUE(run.has_value()) << run.error().ToString();
  EXPECT_EQ(run->views.size(), 1U);
  EXPECT_FALSE(run->counts.Complete());
  EXPECT_EQ(log_.Count(L"WARN map-file rundown incomplete: 1 map events"), 1U);
  EXPECT_EQ(log_.Count(L"7 events and 2 buffers lost"), 1U);
}

// A Windows build that logs no FileRundown event for a view's file: the image event names it, and
// the run is complete.
TEST_F(RundownRunTest, AViewWithoutANameEventIsNamedByItsImageAndTheRunIsComplete) {
  const Result<RundownViews> run = Run(ViewAndImage())(std::stop_token());
  ASSERT_TRUE(run.has_value()) << run.error().ToString();
  ASSERT_EQ(run->views.size(), 1U);
  EXPECT_EQ(run->views.front().nt_path, L"\\Device\\HarddiskVolume9\\i.dll");
  EXPECT_TRUE(run->counts.Complete()) << ToText(run->counts);
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
}

// Views without any image start event are incomplete, and so is a run without a map event.
TEST_F(RundownRunTest, ARunWithoutImageOrMapEventsIsIncomplete) {
  const Result<RundownViews> views = Run(ViewOnly())(std::stop_token());
  ASSERT_TRUE(views.has_value()) << views.error().ToString();
  EXPECT_EQ(views->views.size(), 1U);
  EXPECT_FALSE(views->counts.Complete());
  EXPECT_EQ(log_.Count(L"WARN"), 1U);
  const Result<RundownViews> images = Run({Image(image_)})(std::stop_token());
  ASSERT_TRUE(images.has_value()) << images.error().ToString();
  EXPECT_TRUE(images->views.empty());
  EXPECT_FALSE(images->counts.Complete());
  EXPECT_EQ(log_.Count(L"WARN map-file rundown incomplete: 0 map events, 1 image start events"),
            1U);
}

// A stop that fails is made again by name, and the losses it did not return read as unknown.
TEST_F(RundownRunTest, AStopThatFailsIsMadeByNameAndTheLossesAreUnknown) {
  state_->stop_fails = Error::Win32(kErrorBadLength, L"ControlTraceW");
  const Result<RundownViews> run = Run(ViewAndName())(std::stop_token());
  ASSERT_TRUE(run.has_value()) << run.error().ToString();
  EXPECT_EQ(state_->stops_by_name.load(), 1);
  EXPECT_FALSE(run->counts.losses.has_value());
  EXPECT_FALSE(run->counts.Complete());
  EXPECT_EQ(log_.Count(L"; stop by name: done"), 1U);
}

// The shutdown closes the trace while the consumer drains: the run is canceled, never a short list.
TEST_F(RundownRunTest, ATraceClosedDuringTheDrainCancelsTheRun) {
  state_->outlives_stop = true;
  const MapFileRundown::Run run = Run(ViewAndName());
  std::atomic<std::uint32_t> code{kNoResult};
  static_cast<void>(
      workers_.Submit(workers::Pool::kIo, L"rundown", [&](const std::stop_token& /*stop*/) {
        // A token no one stops: the closed trace alone must cancel the run.
        const Result<RundownViews> views = run(std::stop_token());
        code.store(views ? 0U : views.error().code());
      }));
  EXPECT_TRUE(SessionStops());
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_EQ(code.load(), kErrorCancelled);
  EXPECT_EQ(log_.Count(L"incomplete"), 0U);
}

// A consumer that ends with an error before any event ends the run at once with that error.
TEST_F(RundownRunTest, AConsumerThatFailsEndsTheRunWithItsError) {
  state_->consumer_fails = Error::Win32(kErrorBadLength, L"ProcessTrace");
  const auto before = std::chrono::steady_clock::now();
  const Result<RundownViews> views = Run({})(std::stop_token());
  EXPECT_LT(std::chrono::steady_clock::now() - before, kBound) << "not the 10 s bound";
  ASSERT_FALSE(views.has_value());
  EXPECT_EQ(views.error().code(), kErrorBadLength);
  EXPECT_EQ(state_->stops.load(), 1);
}

// An exception after the session started stops it, and the next run starts its own.
TEST_F(RundownRunTest, AnExceptionAfterTheStartStopsTheSession) {
  state_->open_throws = true;
  MapFileRundown rundown(Run(ViewAndName()));
  EXPECT_FALSE(rundown.Views(std::stop_token()).has_value());
  EXPECT_EQ(state_->stops.load(), 1);
  state_->open_throws = false;
  EXPECT_TRUE(rundown.Views(std::stop_token()).has_value());
  EXPECT_EQ(state_->stops.load(), 2);
}

// A consumer that fails after the first event fails the run: no partial views, and nothing kept
// for a later caller.
TEST_F(RundownRunTest, AConsumerThatFailsAfterTheFirstEventFailsTheRun) {
  state_->consumer_fails = Error::Win32(kErrorBadLength, L"ProcessTrace");
  state_->fails = Fails::kAfterEvents;
  MapFileRundown rundown(Run(ViewOnly()));
  const Result<RundownViews> views = rundown.Views(std::stop_token(), kMaxRundownReuse);
  ASSERT_FALSE(views.has_value());
  EXPECT_EQ(views.error().code(), kErrorBadLength);
  EXPECT_FALSE(rundown.Views(std::stop_token(), kMaxRundownReuse).has_value());
  EXPECT_EQ(state_->starts.load(), 2) << "a failed run is not reused";
}

}  // namespace
}  // namespace qi::etw
