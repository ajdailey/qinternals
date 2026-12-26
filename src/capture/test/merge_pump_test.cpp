// The merge's turns: what one takes, stores and reads, and what it may store while more is queued.

#include "merge_pump.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <latch>
#include <limits>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "command_line_reads.h"
#include "merge_rig.h"
#include "merger.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/capture/known_process.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"
#include "registry_records.h"

namespace qi::capture {
namespace {

using detail::MergePump;
using test::kKey;
using test::kPid;
using test::kWindow;
using test::Make;
using test::ProcessStart;
using test::Rec;
using test::Row;

constexpr std::chrono::seconds kReadWait{30};
constexpr std::int64_t kFarPast = 100'000'000;  // Every record's window has passed.

[[nodiscard]] Rec Map(std::int64_t time) {
  Rec made = Make(Operation::kMapFile, Source::kKernelFile, time);
  made.record.key = kKey;
  return made;
}

struct PumpLimits {
  ChannelLimits manifest = kManifestChannelLimits;
  ChannelLimits kernel = kManifestChannelLimits;
};

// Two channels, a merger and its pump over a clock the test sets.
class PumpRig {
 public:
  explicit PumpRig(const detail::MergeOptions& options = test::MillisecondOptions(),
                   const OpenObjects& open = {}, const PumpLimits& limits = {})
      : kernel_(limits.kernel),
        manifest_(limits.manifest),
        merger_(options, open, open.processes, store_) {}

  void Queue(const Rec& rec) {
    test::Push(rec.channel == Channel::kKernel ? kernel_ : manifest_, rec);
  }

  void SetNow(std::int64_t now) { now_ = now; }

  [[nodiscard]] MergePump::Turn Run() { return pump_.Run(); }
  [[nodiscard]] std::vector<Row> Rows() const { return test::RowsOf(store_); }
  [[nodiscard]] detail::Merger& merger() { return merger_; }
  [[nodiscard]] std::uint64_t dropped() const { return manifest_.TrailingGap(); }
  [[nodiscard]] std::uint64_t stored() const { return store_.Stored(); }

 private:
  std::int64_t now_ = kFarPast;
  EventStore store_{StoreLimits{}};
  RecordChannel kernel_;
  RecordChannel manifest_;
  detail::Merger merger_;
  std::function<std::int64_t()> clock_ = [this] { return now_; };
  MergePump pump_{{.kernel = &kernel_, .manifest = &manifest_}, merger_, clock_};
};

// One channel is emptied while older records are still queued in the other.
TEST(MergePumpTest, ATurnStoresNothingNewerThanWhatIsStillQueued) {
  constexpr std::int64_t kRecords = (3 * MergePump::kChannelRecords) + 1;
  constexpr std::int64_t kSparse = 1000;
  PumpRig rig;
  for (std::int64_t time = 1; time <= kRecords; ++time) {
    rig.Queue(Map(time));
    if (time % kSparse == 0) {
      rig.Queue(Make(Operation::kThreadStart, Source::kProcess, time));
    }
  }
  while (!rig.Run().idle) {
  }
  const std::vector<Row> rows = rig.Rows();
  EXPECT_EQ(rows.size(), static_cast<std::size_t>(kRecords + (kRecords / kSparse)));
  EXPECT_TRUE(std::ranges::is_sorted(rows, {}, [](const Row& row) { return row.event.time; }));
  EXPECT_EQ(rig.merger().Counters().late, 0U);
}

TEST(MergePumpTest, ATurnTakesABoundedPartOfEachChannel) {
  PumpRig rig;
  rig.SetNow(0);
  for (std::size_t i = 0; i <= MergePump::kChannelRecords; ++i) {
    rig.Queue(Map(1));
    rig.Queue(Make(Operation::kThreadStart, Source::kProcess, 1));
  }
  const MergePump::Turn first = rig.Run();
  EXPECT_EQ(first.taken, MergePump::kTurnRecords);
  EXPECT_FALSE(first.emptied);
  EXPECT_FALSE(first.idle);
  const MergePump::Turn second = rig.Run();
  EXPECT_EQ(second.taken, 2U);
  EXPECT_TRUE(second.emptied);
  EXPECT_TRUE(second.idle);
}

TEST(MergePumpTest, ATurnStoresABoundedPartOfWhatIsDue) {
  PumpRig rig;
  rig.SetNow(0);
  constexpr std::size_t kExtra = 10;
  constexpr std::size_t kRecords = MergePump::kTurnStores + kExtra;
  for (std::size_t i = 0; i < kRecords; ++i) {
    rig.Queue(Map(1));
  }
  while (!rig.Run().idle) {
  }
  EXPECT_EQ(rig.stored(), 0U);
  rig.SetNow(kFarPast);
  const MergePump::Turn first = rig.Run();
  EXPECT_EQ(rig.stored(), MergePump::kTurnStores);
  EXPECT_TRUE(first.emptied);
  EXPECT_FALSE(first.idle) << "more is due";
  EXPECT_TRUE(rig.Run().idle);
  EXPECT_EQ(rig.stored(), kRecords);
}

// One process holds the read of its command line up: the others' rows are stored meanwhile, in time
// order, and its own keeps the text the record has.
TEST(MergePumpTest, ACommandLineThatIsNotReadHoldsNoRowUp) {
  constexpr std::size_t kCut = 1023;
  constexpr std::uint64_t kCreateTime = 7;
  constexpr std::uint32_t kLater = kPid + 4;
  const std::wstring cut(kCut, L'x');
  std::latch reading(1);
  std::latch answers(1);
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  const auto reads = std::make_shared<detail::CommandLineReads>(
      [&](std::uint32_t /*pid*/) -> std::optional<RunningCommandLine> {
        reading.count_down();
        answers.wait();
        return RunningCommandLine{.create_time = kCreateTime, .text = cut + L" tail"};
      },
      [&workers](const std::shared_ptr<detail::CommandLineReads>& asked) {
        static_cast<void>(
            workers.Submit(workers::Pool::kIo, L"mock command lines",
                           [asked](const std::stop_token& stop) { asked->Drain(stop); }));
      });
  detail::MergeOptions options = test::MillisecondOptions();
  options.command_lines = reads.get();
  PumpRig rig(options);
  rig.SetNow(kWindow);
  rig.Queue(ProcessStart(1, {.pid = kLater, .create_time = kCreateTime}, L"\\Device\\Mock\\a.exe"));
  rig.Queue(test::KernelProcess(Operation::kKernelProcessStart, 2, {.pid = kLater}, L"a.exe", cut));
  rig.Queue(Make(Operation::kThreadStart, Source::kProcess, 3));
  static_cast<void>(rig.Run());
  reading.wait();
  rig.SetNow(kFarPast);
  EXPECT_TRUE(rig.Run().idle);
  EXPECT_EQ(rig.stored(), 3U);
  answers.count_down();
  reads->Wait(kReadWait, {});
  EXPECT_TRUE(rig.Run().idle);
  const std::vector<Row> rows = rig.Rows();
  ASSERT_EQ(rows.size(), 3U);
  EXPECT_EQ(rows.at(1).command_line, cut);
  EXPECT_TRUE(rows.at(1).Has(event_flag::kCutCommandLine));
  workers.Shutdown(workers::Trigger::kRunEnd);
}

constexpr std::int64_t kRead = 1500;  // The read of the open keys,
constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'1000;

[[nodiscard]] detail::MergeOptions AwaitingKeys() {
  detail::MergeOptions options = test::MillisecondOptions();
  options.await_open_keys = true;
  return options;
}
[[nodiscard]] OpenKeys Keys() {
  return {.time = kRead,
          .end = kRead,
          .keys = {{.object = kKeyObject, .name = L"\\REGISTRY\\MACHINE\\MOCK"}}};
}
[[nodiscard]] Rec Query(std::int64_t time) {
  return test::RegistryOp(Operation::kRegQueryKey, time, {.object = kKeyObject});
}

TEST(MergePumpTest, TheOpenKeysAreDueOnceTheWindowHasPassedSinceTheirRead) {
  PumpRig rig(AwaitingKeys());
  rig.Queue(Query(kRead - 1));
  rig.Queue(Query(kRead + kWindow));
  rig.merger().SetOpenKeys(Keys());
  rig.SetNow(kRead + kWindow - 1);
  EXPECT_FALSE(rig.Run().keys_due);
  rig.SetNow(kRead + kWindow);
  EXPECT_TRUE(rig.Run().keys_due);
  EXPECT_TRUE(rig.Rows().empty());
  rig.merger().SettleOpenKeys({});
  EXPECT_FALSE(rig.Run().keys_due);
  ASSERT_EQ(rig.Rows().size(), 1U);
  EXPECT_EQ(rig.Rows().at(0).path, L"\\REGISTRY\\MACHINE\\MOCK");
}

// Records were dropped and no later one carries the marker yet: a close can be among them.
TEST(MergePumpTest, TheOpenKeysWaitForTheMarkerOfATrailingGap) {
  ChannelLimits two = kManifestChannelLimits;
  two.records = 2;
  PumpRig rig(AwaitingKeys(), {}, {.manifest = two});
  rig.Queue(Query(kRead - 1));
  rig.Queue(Query(kRead + kWindow));  // It alone would make them due.
  rig.Queue(Query(kRead + kWindow));
  ASSERT_NE(rig.dropped(), 0U);
  rig.merger().SetOpenKeys(Keys());
  for (int turn = 0; turn < 2; ++turn) {
    EXPECT_FALSE(rig.Run().keys_due);
  }
  rig.Queue(Query(kRead + kWindow));
  static_cast<void>(rig.Run());
  EXPECT_TRUE(rig.Run().keys_due);
  rig.merger().SettleOpenKeys({});
  static_cast<void>(rig.Run());
  const std::vector<Row> rows = rig.Rows();
  ASSERT_FALSE(rows.empty());
  EXPECT_TRUE(std::ranges::none_of(
      rows, [](const Row& row) { return row.path.starts_with(L"\\REGISTRY"); }));
}

// The marker comes with the channel's next record. Until then a create or delete of a control
// block, or an open or close of a key, can be among the dropped.
TEST(MergePumpTest, ATrailingGapOfEitherChannelEndsTheControlBlocksNames) {
  constexpr std::uint64_t kBlock = 0xFFFF'C000'0000'1000;
  for (const Channel gap : {Channel::kKernel, Channel::kManifest}) {
    ChannelLimits three = kManifestChannelLimits;
    three.records = 3;
    PumpRig rig(test::MillisecondOptions(), {}, {.manifest = three, .kernel = three});
    rig.SetNow(kRead);
    Rec name = Make(Operation::kKcbName, Source::kKernelRegistry, 1);
    name.record.object = kBlock;
    name.name = L"\\REGISTRY\\MACHINE\\MOCK";
    rig.Queue(name);
    for (const std::int64_t time : {kRead - 2, kRead - 1}) {
      Rec event = Make(Operation::kKcbOperation, Source::kKernelRegistry, time);
      event.record.object = kBlock;
      event.record.info = detail::ClassicOpcode(Operation::kRegQueryKey);
      rig.Queue(event);
      rig.Queue(Query(time));
    }
    rig.Queue(Make(Operation::kThreadStart, Source::kProcess, kRead));
    rig.Queue(gap == Channel::kKernel ? Map(kRead)
                                      : Make(Operation::kThreadStart, Source::kProcess, kRead));
    rig.SetNow(kFarPast);
    static_cast<void>(rig.Run());
    const std::vector<Row> rows = rig.Rows();
    ASSERT_GE(rows.size(), 2U);
    EXPECT_EQ(rows.at(0).path, L"");
    EXPECT_EQ(rows.at(1).path, L"");
  }
}

}  // namespace
}  // namespace qi::capture
