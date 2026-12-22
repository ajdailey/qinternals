// The rundown's collector and its sharing: the collector names each MapFileDCStart view by the name
// event of its file key, else by the image event of any view with that key, and counts what it
// read, refused and saw reported lost; MapFileRundown runs one rundown at a time, a caller arriving
// during a run shares its result, a later caller starts a new one unless the last complete result
// is within its reuse period and the cap, and a waiting caller's stop ends its wait.
// map_file_rundown_run_test.cpp covers the run itself.

#include "qi/etw/map_file_rundown.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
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
using test::kHighBase;
using test::kLowBase;
using test::kNamedKey;
using test::kNamelessKey;
using test::kOtherBase;
using test::kViewSize;
using test::MapPayload;
using test::NamePayload;

constexpr std::chrono::seconds kBound{5};
constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::size_t kFailed = 99;  // A result size no run gives.

// `count` views of a run that lost nothing.
[[nodiscard]] RundownViews CompleteViews(std::size_t count) {
  RundownViews views;
  views.views.resize(count);
  views.counts.file_io.at(file_io::kMapFileRundownStart) = 1;
  views.counts.image_starts = 1;
  views.counts.losses = native::EtwLosses{};
  return views;
}

TEST(RundownCollectorTest, ViewsAreNamedByTheirFileKeysNameEvent) {
  RundownCollector collector;
  const std::vector<std::byte> named = MapPayload({.base = kLowBase, .key = kNamedKey});
  const std::vector<std::byte> nameless = MapPayload({.base = kHighBase, .key = kNamelessKey});
  const std::vector<std::byte> later_map = MapPayload({.base = kOtherBase, .key = kNamedKey});
  const std::vector<std::byte> name = NamePayload(kNamedKey, L"\\Device\\HarddiskVolume9\\v.dll");
  const std::vector<std::byte> cut(sizeof(std::uint64_t) - 1);  // Neither event reads.
  collector.Add(FileIo(file_io::kMapFileRundownStart, named));
  collector.Add(FileIo(file_io::kMapFileRundownStart, nameless));
  collector.Add(FileIo(file_io::kMapFile, later_map));            // Not the rundown's.
  collector.Add(FileIo(file_io::kMapFileRundownEnd, later_map));  // Not the start's.
  collector.Add(FileIo(file_io::kFileRundown, name));
  collector.Add(FileIo(file_io::kMapFileRundownStart, cut));
  collector.Add(FileIo(file_io::kName, cut));
  native::EtwEvent other = FileIo(file_io::kMapFileRundownStart, named);
  other.provider = kProcessClass;
  collector.Add(other);

  const std::vector<MappedView> views = collector.Views();
  ASSERT_EQ(views.size(), 2U);
  EXPECT_EQ(views.at(0), (MappedView{.pid = 4,
                                     .base = kLowBase,
                                     .size = kViewSize,
                                     .file_key = kNamedKey,
                                     .name_event = true,
                                     .image_name = false,
                                     .nt_path = L"\\Device\\HarddiskVolume9\\v.dll"}));
  EXPECT_TRUE(views.at(1).nt_path.empty());
  EXPECT_EQ(views.at(1).file_key, kNamelessKey);
  EXPECT_FALSE(views.at(1).name_event);
  const RundownCounts counts = collector.Counts();
  EXPECT_EQ(counts.FileIoEvents(file_io::kMapFileRundownStart), 3U);
  EXPECT_EQ(counts.FileIoEvents(file_io::kMapFile), 1U);
  EXPECT_EQ(counts.FileIoEvents(file_io::kName), 1U);
  EXPECT_EQ(counts.FileIoEvents(file_io::kFileCreate), 0U);
  EXPECT_EQ(counts.FileIoEvents(file_io::kFileRundown), 1U);
  EXPECT_EQ(counts.name_sizes.smallest, cut.size());
  EXPECT_EQ(counts.file_rundown_sizes.smallest, name.size());
  EXPECT_EQ(counts.file_rundown_sizes.largest, name.size());
  ASSERT_EQ(counts.others.size(), 1U);
  EXPECT_EQ(counts.others.front().provider, kProcessClass);
  EXPECT_EQ(counts.others.front().events, 1U);
  EXPECT_EQ(counts.image_starts, 0U);
  EXPECT_EQ(counts.views_named_by_event, 1U);
  EXPECT_EQ(counts.views_named_by_image, 0U);
  EXPECT_EQ(counts.view_keys, 2U);
  EXPECT_EQ(counts.keys_without_name, 1U);
  EXPECT_EQ(counts.decode_failures, 2U);
  const std::wstring first =
      counts.first_failure ? counts.first_failure->ToString() : std::wstring();
  EXPECT_NE(first.find(L"map event"), std::wstring::npos) << first;
  EXPECT_EQ(counts.lost_notices, 0U);
}

constexpr std::uint32_t kOtherPid = 700;
constexpr std::uint32_t kThirdPid = 800;
constexpr const wchar_t* kImagePath = L"\\Device\\HarddiskVolume9\\mock\\a.dll";
constexpr const wchar_t* kOtherPath = L"\\Device\\HarddiskVolume9\\mock\\b.dll";

// Adds `maps`, then the name event of kNamedKey when `name` is set, then `images`.
void Feed(RundownCollector& collector, const std::vector<test::View>& maps,
          const std::vector<std::vector<std::byte>>& images, const wchar_t* name = nullptr) {
  for (const test::View& map : maps) {
    const std::vector<std::byte> payload = MapPayload(map);
    collector.Add(FileIo(file_io::kMapFileRundownStart, payload));
  }
  if (name != nullptr) {
    const std::vector<std::byte> payload = NamePayload(kNamedKey, name);
    collector.Add(FileIo(file_io::kFileRundown, payload));
  }
  for (const std::vector<std::byte>& payload : images) {
    collector.Add(Image(payload));
  }
}

// System has no image event: another process's view of the same file key names System's.
TEST(RundownCollectorTest, AnImageEventNamesEveryViewOfItsFileKey) {
  RundownCollector collector;
  Feed(collector,
       {{.base = kLowBase, .key = kNamedKey},
        {.base = kHighBase, .key = kNamedKey, .pid = kOtherPid},
        {.base = kOtherBase, .key = kNamelessKey}},
       {ImagePayload({.base = kHighBase, .pid = kOtherPid}, kImagePath)});
  const std::vector<MappedView> views = collector.Views();
  ASSERT_EQ(views.size(), 3U);
  EXPECT_EQ(views.at(0), (MappedView{.pid = 4,
                                     .base = kLowBase,
                                     .size = kViewSize,
                                     .file_key = kNamedKey,
                                     .name_event = false,
                                     .image_name = true,
                                     .nt_path = kImagePath}));
  EXPECT_EQ(views.at(1).nt_path, kImagePath);
  EXPECT_TRUE(views.at(2).nt_path.empty());
  EXPECT_FALSE(views.at(2).image_name);
  const RundownCounts counts = collector.Counts();
  EXPECT_EQ(counts.image_starts, 1U);
  EXPECT_EQ(counts.views_named_by_event, 0U);
  EXPECT_EQ(counts.views_named_by_image, 2U);
  EXPECT_EQ(counts.image_name_conflicts, 0U);
  EXPECT_EQ(counts.view_keys, 2U);
  EXPECT_EQ(counts.keys_without_name, 1U);
}

TEST(RundownCollectorTest, ANameEventWinsOverAnImageEvent) {
  RundownCollector collector;
  Feed(collector, {{.base = kLowBase, .key = kNamedKey, .pid = kOtherPid}},
       {ImagePayload({.base = kLowBase, .pid = kOtherPid}, kImagePath)}, kOtherPath);
  const std::vector<MappedView> views = collector.Views();
  ASSERT_EQ(views.size(), 1U);
  EXPECT_EQ(views.front().nt_path, kOtherPath);
  EXPECT_FALSE(views.front().image_name);
  EXPECT_EQ(collector.Counts().views_named_by_event, 1U);
  EXPECT_EQ(collector.Counts().views_named_by_image, 0U);
  EXPECT_EQ(collector.Counts().image_name_conflicts, 0U);
}

// A name event without text names nothing, so the image event does.
TEST(RundownCollectorTest, AnEmptyNameEventLeavesTheNameToTheImageEvent) {
  RundownCollector collector;
  Feed(collector, {{.base = kLowBase, .key = kNamedKey, .pid = kOtherPid}},
       {ImagePayload({.base = kLowBase, .pid = kOtherPid}, kImagePath)}, L"");
  ASSERT_EQ(collector.Views().size(), 1U);
  EXPECT_EQ(collector.Views().front().nt_path, kImagePath);
  EXPECT_TRUE(collector.Views().front().name_event);
}

// Neither an image at a base no view has, nor one of another process at a view's base, names it.
TEST(RundownCollectorTest, AnImageWithoutItsOwnViewNamesNothing) {
  RundownCollector collector;
  Feed(collector, {{.base = kLowBase, .key = kNamedKey}},
       {ImagePayload({.base = kHighBase}, kImagePath),
        ImagePayload({.base = kLowBase, .pid = kOtherPid}, kImagePath)});
  ASSERT_EQ(collector.Views().size(), 1U);
  EXPECT_TRUE(collector.Views().front().nt_path.empty());
  EXPECT_EQ(collector.Counts().image_starts, 2U);
  EXPECT_EQ(collector.Counts().views_named_by_image, 0U);
}

TEST(RundownCollectorTest, TheFirstViewsImageNamesAKeyAndAnotherNameIsCounted) {
  RundownCollector collector;
  Feed(collector,
       {{.base = kLowBase, .key = kNamedKey, .pid = kOtherPid},
        {.base = kHighBase, .key = kNamedKey, .pid = kThirdPid}},
       {ImagePayload({.base = kHighBase, .pid = kThirdPid}, kOtherPath),
        ImagePayload({.base = kLowBase, .pid = kOtherPid}, kImagePath)});
  for (const MappedView& view : collector.Views()) {
    EXPECT_EQ(view.nt_path, kImagePath);
  }
  EXPECT_EQ(collector.Counts().views_named_by_image, 2U);
  EXPECT_EQ(collector.Counts().image_name_conflicts, 1U);
}

// Only the start rundown's events are read, and one that does not decode is counted.
TEST(RundownCollectorTest, OtherImageEventsAreLeftOutAndACutOneIsADecodeFailure) {
  constexpr std::uint8_t kLoad = 10;
  RundownCollector collector;
  Feed(collector, {{.base = kLowBase, .key = kNamedKey}}, {});
  const std::vector<std::byte> image = ImagePayload({.base = kLowBase}, kImagePath);
  collector.Add(Image(image, kLoad));
  EXPECT_EQ(collector.Counts().image_starts, 0U);
  EXPECT_TRUE(collector.Views().front().nt_path.empty());
  const std::vector<std::byte> cut(sizeof(std::uint64_t));
  collector.Add(Image(cut));
  EXPECT_EQ(collector.Counts().image_starts, 1U);
  EXPECT_EQ(collector.Counts().decode_failures, 1U);
}

TEST(RundownCollectorTest, EachLostEventNoticeIsCounted) {
  constexpr std::uint8_t kLostBuffer = 33;
  RundownCollector collector;
  native::EtwEvent event;
  event.provider = kLostEventClass;
  for (const std::uint8_t opcode : {lost_event::kEvent, kLostBuffer, lost_event::kFile}) {
    event.opcode = opcode;
    collector.Add(event);
  }
  event.opcode = 0;  // Not a loss.
  collector.Add(event);
  EXPECT_EQ(collector.Counts().lost_notices, 3U);
}

// Each loss alone makes a rundown incomplete, as no map event or no image start event does; views
// without a name and a run without FileRundown events do not.
TEST(RundownCountsTest, AnyLossOrDecodeFailureIsIncomplete) {
  RundownCounts complete = CompleteViews(0).counts;
  complete.view_keys = 2;
  complete.keys_without_name = 1;
  EXPECT_TRUE(complete.Complete());
  RundownCounts counts = complete;
  counts.losses = native::EtwLosses{.events_lost = 1, .real_time_buffers_lost = 0};
  EXPECT_FALSE(counts.Complete());
  counts = complete;
  counts.losses = native::EtwLosses{.events_lost = 0, .real_time_buffers_lost = 1};
  EXPECT_FALSE(counts.Complete());
  counts = complete;
  counts.losses.reset();
  EXPECT_FALSE(counts.Complete()) << "losses unknown";
  counts = complete;
  counts.lost_notices = 1;
  EXPECT_FALSE(counts.Complete());
  counts = complete;
  counts.decode_failures = 1;
  EXPECT_FALSE(counts.Complete());
  counts = complete;
  counts.file_io.at(file_io::kMapFileRundownStart) = 0;
  EXPECT_FALSE(counts.Complete()) << "no map event";
  counts = complete;
  counts.image_starts = 0;
  EXPECT_FALSE(counts.Complete()) << "no image start event";
}

// A run that blocks until released and returns one view per run so far.
struct HeldRun {
  std::mutex mutex;
  std::condition_variable changed;
  bool released = false;
  int runs = 0;

  [[nodiscard]] MapFileRundown::Run Function() {
    return [this](const std::stop_token& /*stop*/) -> Result<RundownViews> {
      std::unique_lock lock(mutex);
      const int run = ++runs;
      changed.notify_all();
      changed.wait(lock, [this] { return released; });
      return CompleteViews(static_cast<std::size_t>(run));
    };
  }
  void WaitRunning(int count) {
    std::unique_lock lock(mutex);
    changed.wait_for(lock, kBound, [this, count] { return runs >= count; });
  }
  void Release() {
    const std::scoped_lock lock(mutex);
    released = true;
    changed.notify_all();
  }
};

void WaitForWaiter(MapFileRundown& rundown) {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (rundown.waiting() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(rundown.waiting(), 1U);
}

TEST(MapFileRundownTest, ACallerDuringARunSharesItAndALaterOneStartsAnother) {
  test_support::RecordingLogSink log;
  HeldRun held;
  MapFileRundown rundown(held.Function());
  std::atomic<std::size_t> first{0};
  std::atomic<std::size_t> second{0};
  {
    workers::Workers workers({}, log);
    static_cast<void>(workers.Submit(workers::Pool::kIo, L"first", [&](const std::stop_token& s) {
      const Result<RundownViews> views = rundown.Views(s);
      first.store(views ? views->views.size() : kFailed);
    }));
    held.WaitRunning(1);
    static_cast<void>(workers.Submit(workers::Pool::kIo, L"second", [&](const std::stop_token& s) {
      const Result<RundownViews> views = rundown.Views(s);
      second.store(views ? views->views.size() : kFailed);
    }));
    WaitForWaiter(rundown);
    held.Release();
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while ((first.load() == 0 || second.load() == 0) &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    workers.Shutdown(workers::Trigger::kRunEnd);
  }
  EXPECT_EQ(first.load(), 1U);
  EXPECT_EQ(second.load(), 1U);
  EXPECT_EQ(held.runs, 1);
  const Result<RundownViews> later = rundown.Views(std::stop_token());
  ASSERT_TRUE(later.has_value());
  EXPECT_EQ(later->views.size(), 2U);
  EXPECT_EQ(held.runs, 2);
}

TEST(MapFileRundownTest, AWaitingCallersStopEndsItsWait) {
  test_support::RecordingLogSink log;
  HeldRun held;
  MapFileRundown rundown(held.Function());
  workers::Workers workers({}, log);
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"runner", [&](const std::stop_token& s) {
    const Result<RundownViews> views = rundown.Views(s);
    EXPECT_TRUE(views.has_value());
  }));
  held.WaitRunning(1);
  std::stop_source stop;
  std::atomic<std::uint32_t> code{0};
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"waiter", [&](const std::stop_token&) {
    const Result<RundownViews> views = rundown.Views(stop.get_token());
    code.store(views ? 0U : views.error().code());
  }));
  WaitForWaiter(rundown);
  stop.request_stop();
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (code.load() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(code.load(), kErrorCancelled);
  held.Release();
  workers.Shutdown(workers::Trigger::kRunEnd);
}

[[nodiscard]] std::size_t SizeOf(const Result<RundownViews>& views) {
  return views ? views->views.size() : kFailed;
}

// A clock the test moves.
struct TestClock {
  std::chrono::steady_clock::time_point now{};

  [[nodiscard]] MapFileRundown::Clock Function() {
    return [this] { return now; };
  }
};

// A result is reused within the caller's period and the cap, and discarded after.
TEST(MapFileRundownTest, TwoCallsWithinThePeriodStartOneRundown) {
  int runs = 0;
  TestClock clock;
  MapFileRundown rundown(
      [&runs](const std::stop_token& /*stop*/) -> Result<RundownViews> {
        ++runs;
        return CompleteViews(static_cast<std::size_t>(runs));
      },
      clock.Function());
  constexpr std::chrono::seconds kPeriod{5};
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kPeriod)), 1U);
  clock.now += kPeriod - std::chrono::seconds{1};
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kPeriod)), 1U);
  EXPECT_EQ(runs, 1);
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token())), 2U) << "no reuse asked";
  clock.now += kPeriod;
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kPeriod)), 3U) << "too old";
  clock.now += std::chrono::seconds{1};
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), std::chrono::hours{1})), 3U);
  clock.now += kMaxRundownReuse;
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), std::chrono::hours{1})), 4U) << "past the cap";
  EXPECT_EQ(runs, 4);
}

// An incomplete result goes to its callers and is not kept: the next caller starts another run.
TEST(MapFileRundownTest, AnIncompleteResultIsNotReused) {
  int runs = 0;
  MapFileRundown rundown([&runs](const std::stop_token& /*stop*/) -> Result<RundownViews> {
    ++runs;
    RundownViews views = CompleteViews(2);
    views.counts.losses = native::EtwLosses{.events_lost = 1, .real_time_buffers_lost = 0};
    return views;
  });
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kMaxRundownReuse)), 2U);
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kMaxRundownReuse)), 2U);
  EXPECT_EQ(runs, 2);
}

}  // namespace
}  // namespace qi::etw
