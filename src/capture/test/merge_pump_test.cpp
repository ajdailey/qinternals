// The merge's turns: what one takes, stores and reads, and what it may store while more is queued.

#include "merge_pump.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "merge_rig.h"
#include "merger.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/capture/known_process.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/record_channel.h"

namespace qi::capture {
namespace {

using detail::MergePump;
using test::kKey;
using test::kPid;
using test::kWindow;
using test::Make;
using test::Rec;
using test::Row;

constexpr std::int64_t kFarPast = 100'000'000;  // Every record's window has passed.

[[nodiscard]] Rec Map(std::int64_t time) {
  Rec made = Make(Operation::kMapFile, Source::kKernelFile, time);
  made.record.key = kKey;
  return made;
}

// Two channels, a merger and its pump over a clock the test sets.
class PumpRig {
 public:
  explicit PumpRig(const detail::MergeOptions& options = test::MillisecondOptions(),
                   const OpenObjects& open = {})
      : merger_(options, open, open.processes, store_) {}

  void Queue(const Rec& rec) {
    test::Push(rec.channel == Channel::kKernel ? kernel_ : manifest_, rec);
  }

  void SetNow(std::int64_t now) { now_ = now; }

  [[nodiscard]] MergePump::Turn Run() { return pump_.Run(); }
  [[nodiscard]] std::vector<Row> Rows() const { return test::RowsOf(store_); }
  [[nodiscard]] detail::Merger& merger() { return merger_; }
  [[nodiscard]] std::uint64_t stored() const { return store_.Stored(); }

 private:
  std::int64_t now_ = kFarPast;
  EventStore store_{StoreLimits{}};
  RecordChannel kernel_{kManifestChannelLimits};
  RecordChannel manifest_{kManifestChannelLimits};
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

// A capture starts beside many processes with long command lines.
TEST(MergePumpTest, ATurnReadsAFewCommandLines) {
  constexpr std::size_t kCut = 1023;
  constexpr std::uint32_t kProcesses = (2 * MergePump::kTurnReads) + 1;
  constexpr std::uint64_t kCreateTime = 7;
  const std::wstring cut(kCut, L'x');
  OpenObjects open;
  for (std::uint32_t i = 0; i < kProcesses; ++i) {
    open.processes.push_back({.key = {.pid = kPid + (4 * i), .create_time = kCreateTime},
                              .parent_pid = 4,
                              .name = L"mock.exe"});
  }
  std::size_t reads = 0;
  detail::MergeOptions options = test::MillisecondOptions();
  options.read_command_line = [&](std::uint32_t /*pid*/) -> std::optional<RunningCommandLine> {
    ++reads;
    return RunningCommandLine{.create_time = kCreateTime, .text = cut + L" tail"};
  };
  PumpRig rig(options, open);
  rig.SetNow(kWindow);
  for (const KnownProcess& process : open.processes) {
    rig.Queue(
        test::KernelProcess(Operation::kKernelProcessRundown, 1, process.key, L"mock.exe", cut));
    Rec thread = Make(Operation::kThreadStart, Source::kProcess, 2);
    thread.record.pid = process.key.pid;
    rig.Queue(thread);
  }
  for (std::size_t turn = 1; turn <= 3; ++turn) {
    EXPECT_EQ(rig.Run().idle, turn == 3);
    EXPECT_EQ(reads, std::min<std::size_t>(turn * MergePump::kTurnReads, kProcesses));
  }
  rig.SetNow(kFarPast);
  EXPECT_TRUE(rig.Run().idle);
  const std::vector<Row> rows = rig.Rows();
  ASSERT_EQ(rows.size(), kProcesses);
  EXPECT_TRUE(std::ranges::all_of(
      rows, [&](const Row& row) { return row.command_line == cut + L" tail"; }));
}

}  // namespace
}  // namespace qi::capture
