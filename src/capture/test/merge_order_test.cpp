// The Merger's order, reorder window, gaps and bounds.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "merge_rig.h"
#include "qi/capture/event.h"
#include "qi/capture/merge_counters.h"

namespace qi::capture {
namespace {

using test::FileCreate;
using test::FileEnd;
using test::FileOp;
using test::kKey;
using test::kObject;
using test::kStep;
using test::kT;
using test::kWindow;
using test::Make;
using test::MergeRig;
using test::Rec;
using test::Row;

[[nodiscard]] std::vector<std::int64_t> Times(const std::vector<Row>& rows) {
  std::vector<std::int64_t> times;
  times.reserve(rows.size());
  for (const Row& row : rows) {
    times.push_back(row.event.time);
  }
  return times;
}

enum class Thread : std::uint64_t {};

[[nodiscard]] Rec ThreadStart(std::int64_t time, Thread thread) {
  Rec made = Make(Operation::kThreadStart, Source::kProcess, time);
  made.record.value = static_cast<std::uint64_t>(thread);
  return made;
}

[[nodiscard]] Rec Map(std::int64_t time) {
  Rec made = Make(Operation::kMapFile, Source::kKernelFile, time);
  made.record.key = kKey;
  return made;
}

TEST(MergeOrderTest, ARecordIsStoredOnceItsWindowPassedAndNotBefore) {
  MergeRig rig;
  rig.Add(ThreadStart(kT, Thread{1}));
  rig.merger().Advance(kT + kWindow - 1);
  EXPECT_TRUE(rig.Rows().empty());
  rig.merger().Advance(kT + kWindow);
  EXPECT_EQ(rig.Rows().size(), 1U);
}

TEST(MergeOrderTest, RowsStandInTimeOrderWhateverTheArrivalOrder) {
  // Each round is one arrival order of the same records.
  constexpr std::uint32_t kRecords = 40;
  constexpr int kRounds = 50;
  std::vector<Rec> records;
  records.reserve(kRecords);
  for (std::uint32_t i = 0; i < kRecords; ++i) {
    records.push_back(i % 3 == 0 ? Map(kT + i) : ThreadStart(kT + i, Thread{i}));
  }
  const std::uint32_t seed = std::random_device()();
  SCOPED_TRACE(seed);
  std::mt19937 random(seed);
  for (int round = 0; round < kRounds; ++round) {
    std::ranges::shuffle(records, random);
    MergeRig rig;
    rig.AddAll(records);
    rig.merger().Advance(kT + kRecords + kWindow);
    const std::vector<std::int64_t> times = Times(rig.Rows());
    ASSERT_EQ(times.size(), records.size());
    EXPECT_TRUE(std::ranges::is_sorted(times)) << "round " << round;
    EXPECT_EQ(rig.merger().Counters().late, 0U);
  }
}

// Equal times: the kernel session's record first, then each channel's own order, however the
// channels interleave.
TEST(MergeOrderTest, EqualTimesKeepOneOrder) {
  constexpr std::uint32_t kThreads = 40;
  for (const std::uint32_t map_at : {1U, 10U, kThreads}) {
    MergeRig rig;
    for (std::uint32_t thread = 1; thread <= kThreads; ++thread) {
      if (thread == map_at) {
        rig.Add(Map(kT));
      }
      rig.Add(ThreadStart(kT, Thread{thread}));
    }
    const std::vector<Row> rows = rig.Finish();
    ASSERT_EQ(rows.size(), kThreads + 1);
    EXPECT_EQ(rows.front().event.kind, EventKind::kFileMap) << map_at;
    for (std::uint32_t thread = 1; thread <= kThreads; ++thread) {
      EXPECT_EQ(rows.at(thread).event.value, thread);
    }
  }
}

TEST(MergeOrderTest, ARecordOlderThanTheWindowIsStoredMarkedAndCounted) {
  MergeRig rig;
  rig.Add(ThreadStart(kT, Thread{1}));
  rig.merger().Advance(kT + kWindow);
  rig.Add(ThreadStart(kT - 1, Thread{2}));
  rig.merger().Advance(kT + kWindow);
  const std::vector<Row> rows = rig.Rows();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(1).event.value, 2U);
  EXPECT_FALSE(rows.at(0).Has(event_flag::kLate));
  EXPECT_TRUE(rows.at(1).Has(event_flag::kLate));
  EXPECT_EQ(rig.merger().Counters().late, 1U);
}

TEST(MergeOrderTest, AFullWindowStoresItsOldestRecordsEarlyAndCountsThem) {
  detail::MergeOptions options = test::MillisecondOptions();
  constexpr std::uint32_t kRecords = 25;
  constexpr std::uint32_t kHeld = 10;
  options.max_held = kHeld;
  MergeRig rig(options);
  for (std::uint32_t i = 0; i < kRecords; ++i) {
    rig.Add(ThreadStart(kT + i, Thread{i}));
  }
  EXPECT_EQ(rig.Rows().size(), kRecords - kHeld);
  const MergeCounters counters = rig.merger().Counters();
  EXPECT_EQ(counters.early, kRecords - kHeld);
  EXPECT_EQ(counters.held, kHeld);
  EXPECT_EQ(counters.peak_held, kHeld + 1);
}

TEST(MergeOrderTest, TheWindowIsBoundedByItsPartsBytesToo) {
  detail::MergeOptions options = test::MillisecondOptions();
  constexpr std::size_t kHeldBytes = 1000;
  constexpr std::uint32_t kRecords = 20;
  const std::wstring path(100, L'a');  // 200 bytes: five fit.
  options.max_held_bytes = kHeldBytes;
  MergeRig rig(options);
  for (std::uint32_t i = 0; i < kRecords; ++i) {
    rig.Add(FileCreate(kT + i, path, {.irp = 0, .object = kObject + i}));
  }
  EXPECT_LE(rig.merger().Counters().held_bytes, kHeldBytes);
  EXPECT_EQ(rig.Rows().size(), 15U);
}

TEST(MergeOrderTest, AGapOnEitherChannelIsAMarkerAtItsPlace) {
  constexpr std::uint32_t kLost = 77;
  for (const Channel channel : {Channel::kManifest, Channel::kKernel}) {
    MergeRig rig;
    rig.Add(ThreadStart(kT, Thread{1}));
    rig.Add(channel == Channel::kKernel ? Map(kT + 1) : ThreadStart(kT + 1, Thread{2}), kLost);
    rig.Add(ThreadStart(kT + 2, Thread{3}));
    const std::vector<Row> rows = rig.Finish();
    ASSERT_EQ(rows.size(), 4U);
    EXPECT_EQ(rows.at(1).event.kind, EventKind::kDropped);
    EXPECT_EQ(rows.at(1).event.value, kLost);
    EXPECT_EQ(rows.at(1).event.time, kT + 1);
    EXPECT_EQ(rows.at(1).event.info, static_cast<std::uint32_t>(channel));
    EXPECT_EQ(rows.at(2).event.time, kT + 1);
    EXPECT_EQ(rig.store().Stored(), 3U) << "a marker is no event";
  }
}

TEST(MergeOrderTest, ATrailingGapIsTheLastRow) {
  MergeRig rig;
  constexpr std::uint32_t kLost = 5;
  rig.Add(ThreadStart(kT, Thread{1}));
  static_cast<void>(rig.Finish());
  rig.merger().TrailingGap(Channel::kKernel, 0);
  rig.merger().TrailingGap(Channel::kManifest, kLost);
  const std::vector<Row> rows = rig.Rows();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(1).event.kind, EventKind::kDropped);
  EXPECT_EQ(rows.at(1).event.value, kLost);
  EXPECT_EQ(rows.at(1).event.time, kT);
}

// A name learned before a gap can have ended in it: the rows that use it say so.
TEST(MergeOrderTest, ARowNamedFromBeforeAGapIsMarked) {
  MergeRig rig;
  rig.AddAll({FileCreate(kT, L"\\Device\\Mock\\a.txt"), FileEnd(kT + 1),
              FileOp(Operation::kFileRead, kT + 2), FileEnd(kT + 3)});
  rig.Add(FileOp(Operation::kFileRead, kT + kStep), 1);
  rig.Add(FileEnd(kT + kStep + 1));
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 4U);
  EXPECT_FALSE(rows.at(1).Has(event_flag::kNameBeforeGap));
  EXPECT_EQ(rows.at(3).path, L"\\Device\\Mock\\a.txt");
  EXPECT_TRUE(rows.at(3).Has(event_flag::kNameBeforeGap));
}

// The process started after the gap: a name from before it is marked, and one from after is not.
TEST(MergeOrderTest, OnlyTheNamesFromBeforeAGapMarkAProcessStartedAfterIt) {
  constexpr std::uint32_t kChild = 5000;
  MergeRig rig;
  rig.AddAll({FileCreate(kT, L"\\Device\\Mock\\a.txt"), FileEnd(kT + 1)});
  rig.Add(test::ProcessStart(kT + 2, {.pid = kChild, .create_time = 1}, L"mock.exe"), 1);
  Rec read = FileOp(Operation::kFileRead, kT + 3);
  Rec create = FileCreate(kT + 4, L"b.txt", {.irp = 0, .object = kObject + 1, .key = kKey + 1});
  read.record.pid = kChild;
  create.record.pid = kChild;
  rig.AddAll({read, create});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_GE(rows.size(), 3U);
  const Row& reads = rows.at(rows.size() - 2);
  EXPECT_EQ(reads.path, L"\\Device\\Mock\\a.txt");
  EXPECT_TRUE(reads.Has(event_flag::kNameBeforeGap));
  EXPECT_EQ(rows.back().path, L"b.txt");
  EXPECT_FALSE(rows.back().Has(event_flag::kNameBeforeGap));
}

TEST(MergeOrderTest, AStoreSetLaterTakesOnlyLaterRowsWithTheNamesKept) {
  MergeRig rig;
  EventStore second{StoreLimits{}};
  rig.AddAll({FileCreate(kT, L"\\Device\\Mock\\a.txt"), FileEnd(kT + 1),
              FileOp(Operation::kFileRead, kT + kStep), FileEnd(kT + kStep + 1)});
  rig.merger().SetStore(second, kT + 2);
  EXPECT_TRUE(rig.Finish().empty());
  const std::vector<Row> rows = test::RowsOf(second);
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).path, L"\\Device\\Mock\\a.txt");
}

// A gap from before a Clear belongs to the rows it removed.
TEST(MergeOrderTest, AMarkerFromBeforeTheNewStoresTimeIsLeftOut) {
  MergeRig rig;
  EventStore second{StoreLimits{}};
  rig.Add(ThreadStart(kT, Thread{1}), 3);
  rig.Add(ThreadStart(kT + 2, Thread{2}), 4);
  rig.merger().SetStore(second, kT + 1);
  static_cast<void>(rig.Finish());
  const std::vector<Row> rows = test::RowsOf(second);
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).event.kind, EventKind::kDropped);
  EXPECT_EQ(rows.at(0).event.value, 4U);
  EXPECT_EQ(rows.at(1).event.value, 2U);
}

}  // namespace
}  // namespace qi::capture
