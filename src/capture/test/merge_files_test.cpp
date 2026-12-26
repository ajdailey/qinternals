// The Merger's file, view map and filter joins.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "merge_rig.h"
#include "qi/capture/decoders.h"
#include "qi/capture/event.h"
#include "qi/capture/open_objects.h"

namespace qi::capture {
namespace {

using test::FileCreate;
using test::FileEnd;
using test::FileOp;
using test::kIrp;
using test::kKey;
using test::kNotFound;
using test::kObject;
using test::kStep;
using test::kT;
using test::kWindow;
using test::Make;
using test::MergeRig;
using test::Rec;
using test::Row;

constexpr const wchar_t* kPathA = L"\\Device\\Mock\\dir\\a.txt";
constexpr const wchar_t* kPathB = L"\\Device\\Mock\\dir\\b.txt";

// The rows of `recs` arriving as given and in reverse: a join must not depend on the order.
[[nodiscard]] std::vector<Row> BothOrders(std::vector<Rec> recs) {
  MergeRig forward;
  forward.AddAll(recs);
  const std::vector<Row> rows = forward.Finish();
  std::ranges::reverse(recs);
  MergeRig backward;
  backward.AddAll(recs);
  const std::vector<Row> reversed = backward.Finish();
  EXPECT_EQ(rows.size(), reversed.size());
  for (std::size_t i = 0; i < std::min(rows.size(), reversed.size()); ++i) {
    EXPECT_EQ(rows.at(i).event.kind, reversed.at(i).event.kind) << i;
    EXPECT_EQ(rows.at(i).event.duration, reversed.at(i).event.duration) << i;
    EXPECT_EQ(rows.at(i).event.flags, reversed.at(i).event.flags) << i;
    EXPECT_EQ(rows.at(i).path, reversed.at(i).path) << i;
    EXPECT_EQ(rows.at(i).detail, reversed.at(i).detail) << i;
  }
  return rows;
}

TEST(MergeFilesTest, AnOperationTakesItsCompletionsStatusDurationAndInformation) {
  constexpr std::uint64_t kOffset = 4096;
  constexpr std::uint32_t kSize = 512;
  Rec read = FileOp(Operation::kFileRead, kT + kStep);
  read.record.value = kOffset;
  read.record.size = kSize;
  const std::vector<Row> rows =
      BothOrders({FileCreate(1000, kPathA), FileEnd(1003, {.information = 1}), read,
                  FileEnd(1017, {.status = kNotFound, .information = 100})});
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).event.kind, EventKind::kFileCreate);
  EXPECT_EQ(rows.at(0).event.duration, 3);
  EXPECT_EQ(rows.at(0).event.value, 1U) << "opened";
  EXPECT_EQ(rows.at(0).path, kPathA);
  EXPECT_EQ(rows.at(1).event.status, kNotFound);
  EXPECT_EQ(rows.at(1).event.duration, 7);
  EXPECT_EQ(rows.at(1).event.value, kOffset);
  EXPECT_EQ(rows.at(1).event.value2, 100U) << "transferred";
  EXPECT_EQ(rows.at(1).event.size, kSize);
  EXPECT_EQ(rows.at(1).path, kPathA);
  EXPECT_TRUE(rows.at(1).Has(event_flag::kHasStatus));
  EXPECT_FALSE(rows.at(1).Has(event_flag::kUnpaired));
}

TEST(MergeFilesTest, AnOperationWithoutItsCompletionIsStoredUnpairedAtTheWindowsEnd) {
  MergeRig rig;
  rig.Add(FileCreate(kT, kPathA));
  rig.merger().Advance(kT + kWindow);
  rig.Add(FileEnd(kT + kWindow + 1));
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_TRUE(rows.at(0).Has(event_flag::kUnpaired));
  EXPECT_FALSE(rows.at(0).Has(event_flag::kHasStatus));
  EXPECT_EQ(rows.at(0).event.duration, kNoDuration);
  EXPECT_EQ(rig.merger().Counters().unpaired, 1U);
  EXPECT_EQ(rig.merger().Counters().lone_ends, 1U);
}

// A join runs forward in time, so no duration is below 0: a capture file with one is refused.
TEST(MergeFilesTest, ACompletionFromBeforeItsOperationJoinsNothing) {
  const std::vector<Row> rows = BothOrders({FileCreate(kT + 2, kPathA), FileEnd(kT)});
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_TRUE(rows.at(0).Has(event_flag::kUnpaired));
  EXPECT_EQ(rows.at(0).event.duration, kNoDuration);
}

// The IRP's second use begins before a completion came: the completion is the second's.
TEST(MergeFilesTest, AReusedIrpPairsEachUseWithItsOwnCompletion) {
  const std::vector<Row> rows = BothOrders(
      {FileCreate(1000, kPathA), FileCreate(1010, kPathB, {.object = kObject + 8, .key = kKey + 8}),
       FileEnd(1015, {.status = kNotFound}), FileCreate(1020, kPathA, {.object = kObject + 16}),
       FileEnd(1021)});
  ASSERT_EQ(rows.size(), 3U);
  EXPECT_TRUE(rows.at(0).Has(event_flag::kUnpaired));
  EXPECT_EQ(rows.at(1).event.status, kNotFound);
  EXPECT_EQ(rows.at(1).event.duration, 5);
  EXPECT_EQ(rows.at(2).event.status, 0U);
  EXPECT_EQ(rows.at(2).event.duration, 1);
}

// The completion of the first operation and the start of the next one on its IRP were lost: the
// next completion is the second's.
TEST(MergeFilesTest, ACompletionPastAGapInItsChannelJoinsNothing) {
  constexpr std::int64_t kTook = 500;
  for (const Channel lossy : {Channel::kManifest, Channel::kKernel}) {
    MergeRig rig;
    Rec map = Make(Operation::kMapFile, Source::kKernelFile, kT + 1);
    map.record.key = kKey;
    rig.Add(FileCreate(kT, kPathA));
    rig.Add(map, lossy == Channel::kKernel ? 2 : 0);
    rig.Add(FileEnd(kT + kTook, {.status = kNotFound}), lossy == Channel::kManifest ? 2 : 0);
    const std::vector<Row> rows = rig.Finish();
    ASSERT_EQ(rows.size(), 3U);
    const bool lost = lossy == Channel::kManifest;
    EXPECT_EQ(rows.at(0).Has(event_flag::kUnpaired), lost);
    EXPECT_EQ(rows.at(0).event.duration, lost ? kNoDuration : kTook);
    EXPECT_EQ(rows.at(0).event.status, lost ? 0U : kNotFound);
    EXPECT_EQ(rig.merger().Counters().lone_ends, lost ? 1U : 0U);
  }
}

TEST(MergeFilesTest, APathBeforeAGapJoinsNoOperationAfterIt) {
  Rec target = FileOp(Operation::kFileRenamePath, kT);
  target.detail = kPathB;
  MergeRig rig;
  rig.Add(target);
  rig.Add(FileOp(Operation::kFileSetInformation, kT + 1), 1);
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(1).event.kind, EventKind::kFileSetInformation);
  EXPECT_EQ(rig.merger().Counters().lone_paths, 1U);
}

TEST(MergeFilesTest, ARenamesPathJoinsItFromEitherSideAndNamesLaterOperations) {
  for (const std::int64_t path_time : {1009, 1011}) {
    Rec target = FileOp(Operation::kFileRenamePath, path_time);
    target.detail = L"b.txt";
    const std::vector<Row> rows = BothOrders(
        {FileCreate(1000, kPathA), FileEnd(1001), FileOp(Operation::kFileSetInformation, 1010),
         target, FileEnd(1015), FileOp(Operation::kFileWrite, 1020), FileEnd(1021)});
    ASSERT_EQ(rows.size(), 3U) << path_time;
    EXPECT_EQ(rows.at(1).event.kind, EventKind::kFileRename);
    EXPECT_EQ(rows.at(1).path, kPathA);
    EXPECT_EQ(rows.at(1).detail, kPathB);
    EXPECT_EQ(rows.at(1).event.duration, 5);
    EXPECT_EQ(rows.at(2).path, kPathB);
  }
}

TEST(MergeFilesTest, ARenameThatFailedKeepsTheName) {
  Rec target = FileOp(Operation::kFileRenamePath, kT + kStep + 1);
  target.detail = kPathB;
  const std::vector<Row> rows = BothOrders(
      {FileCreate(1000, kPathA), FileEnd(1001), FileOp(Operation::kFileRename, 1010), target,
       FileEnd(1015, {.status = kNotFound}), FileOp(Operation::kFileWrite, 1020), FileEnd(1021)});
  ASSERT_EQ(rows.size(), 3U);
  EXPECT_EQ(rows.at(2).path, kPathA);
}

TEST(MergeFilesTest, APathWithoutItsOperationIsCounted) {
  MergeRig rig;
  rig.AddAll({FileOp(Operation::kFileDeletePath, kT), FileOp(Operation::kFileRead, kT + 1)});
  EXPECT_EQ(rig.Finish().size(), 1U);
  EXPECT_EQ(rig.merger().Counters().lone_paths, 1U);
}

TEST(MergeFilesTest, AReusedFileObjectAndKeyNeverKeepTheirOldNames) {
  Rec key_deleted = Make(Operation::kFileNameDelete, Source::kFile, kT + 4);
  key_deleted.record.key = kKey;
  const std::vector<Row> rows = BothOrders(
      {FileCreate(1000, kPathA), FileEnd(1001),
       FileOp(Operation::kFileClose, 1002, {.irp = kIrp + 8}), FileEnd(1003, {.irp = kIrp + 8}),
       key_deleted, FileOp(Operation::kFileRead, 1010), FileEnd(1011), FileCreate(1020, kPathB),
       FileEnd(1021), FileOp(Operation::kFileRead, 1030), FileEnd(1031)});
  ASSERT_EQ(rows.size(), 5U);
  EXPECT_EQ(rows.at(1).path, kPathA) << "the close itself";
  EXPECT_EQ(rows.at(2).path, L"") << "the object and key after both ended";
  EXPECT_EQ(rows.at(4).path, kPathB);
}

TEST(MergeFilesTest, AFailedCreateNamesNothing) {
  const std::vector<Row> rows =
      BothOrders({FileCreate(1000, kPathA), FileEnd(1001, {.status = kNotFound}),
                  FileOp(Operation::kFileRead, 1010), FileEnd(1011)});
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).path, kPathA);
  EXPECT_EQ(rows.at(1).path, L"");
}

// A create older than rows already stored may be of an object closed since: it names nothing.
TEST(MergeFilesTest, ALateCreateNamesNoLaterOperation) {
  MergeRig rig;
  rig.AddAll({FileOp(Operation::kFileClose, kT), FileEnd(kT + 1)});
  rig.merger().Advance(kT + 1 + kWindow);
  rig.Add(FileCreate(kT - 1, kPathA, {.irp = kIrp + 1}));
  rig.AddAll({FileOp(Operation::kFileRead, kT + 2 + kWindow), FileEnd(kT + 3 + kWindow)});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 3U);
  EXPECT_EQ(rows.at(1).path, kPathA);
  EXPECT_EQ(rows.at(2).path, L"");
}

TEST(MergeFilesTest, AFileOpenBeforeTheStartIsNamedByObjectAndTeachesItsKey) {
  OpenObjects open;
  open.files.push_back({.object = kObject, .name = kPathA});
  MergeRig rig(test::MillisecondOptions(), open);
  Rec map = Make(Operation::kMapFile, Source::kKernelFile, kT + 2);
  map.record.key = kKey;
  rig.AddAll({FileOp(Operation::kFileRead, kT), FileEnd(kT + 1), map});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).path, kPathA);
  EXPECT_EQ(rows.at(1).event.kind, EventKind::kFileMap);
  EXPECT_EQ(rows.at(1).path, kPathA) << "a map event has the key alone";
}

TEST(MergeFilesTest, TheKernelSessionsRecordsNameKeysAndMakeNoRows) {
  Rec name = Make(Operation::kKernelFileName, Source::kKernelFile, kT);
  name.record.object = kKey;
  name.name = kPathA;
  Rec tie = Make(Operation::kKernelFileOperation, Source::kKernelFile, kT + 1);
  tie.record.object = kObject;
  tie.record.key = kKey;
  Rec unmap = Make(Operation::kUnmapFile, Source::kKernelFile, kT + 2);
  unmap.record.key = kKey;
  const std::vector<Row> rows =
      BothOrders({name, tie, unmap, FileOp(Operation::kFileRead, 1003, {.key = 0}), FileEnd(1004)});
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).event.kind, EventKind::kFileUnmap);
  EXPECT_EQ(rows.at(0).path, kPathA);
  EXPECT_EQ(rows.at(1).path, kPathA) << "by the object the kernel record tied to the key";
}

TEST(MergeFilesTest, TheKernelSessionsNameDeleteEndsAKeysName) {
  Rec named = Make(Operation::kKernelFileName, Source::kKernelFile, kT);
  named.record.object = kKey;
  named.name = kPathA;
  Rec deleted = Make(Operation::kKernelFileNameDelete, Source::kKernelFile, kT + 2);
  deleted.record.object = kKey;
  Rec map = Make(Operation::kMapFile, Source::kKernelFile, kT + 1);
  map.record.key = kKey;
  Rec reused = map;
  reused.record.time = kT + 3;
  const std::vector<Row> rows = BothOrders({named, map, deleted, reused});
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).path, kPathA);
  EXPECT_EQ(rows.at(1).path, L"");
}

// A call of the filter routine `routine`.
struct Call {
  std::uint64_t routine = 0;
  std::uint32_t major = irp_major::kQueryVolumeInformation;
};

[[nodiscard]] Rec Filter(std::int64_t time, const Call& call) {
  Rec made = Make(Operation::kFilterOperation, Source::kKernelFile, time);
  made.record.irp = kIrp;
  made.record.object = kObject;
  made.record.value = call.routine;
  made.record.info = call.major;
  return made;
}

// Three filters report one volume query, then the thread repeats it on the same IRP.
TEST(MergeFilesTest, AnOperationThroughSeveralFiltersIsOneRow) {
  constexpr std::int64_t kAgain = kT + kStep;
  MergeRig rig;
  rig.AddAll({FileCreate(kT, kPathA), FileEnd(kT + 1), Filter(kT + 2, {.routine = 1}),
              Filter(kT + 3, {.routine = 2}), Filter(kT + 4, {.routine = 3}),
              Filter(kAgain, {.routine = 1}), Filter(kAgain + 1, {.routine = 2}),
              Filter(kAgain + 2, {.routine = 2, .major = irp_major::kDeviceControl})});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 4U);
  EXPECT_EQ(rows.at(1).event.kind, EventKind::kVolumeQuery);
  EXPECT_EQ(rows.at(1).path, kPathA);
  EXPECT_EQ(rows.at(2).event.time, kAgain);
  EXPECT_EQ(rows.at(3).event.kind, EventKind::kDeviceControl);
  EXPECT_FALSE(rows.at(1).Has(event_flag::kHasStatus));
}

// Several threads' passes interleave, those of two of them on one IRP and object address.
TEST(MergeFilesTest, InterleavedThreadsEachHaveOneRowAnOperation) {
  constexpr std::uint32_t kThreads = 64;
  detail::MergeOptions options = test::MillisecondOptions();
  options.max_filter_threads = kThreads;
  MergeRig rig(options);
  std::int64_t time = kT;
  for (int operation = 0; operation < 2; ++operation) {
    for (const std::uint64_t routine : {1, 2, 3}) {
      for (std::uint32_t thread = 1; thread <= kThreads; ++thread) {
        Rec call = Filter(time++, {.routine = routine});
        call.record.tid = 4 * thread;
        rig.Add(call);
      }
    }
  }
  EXPECT_EQ(rig.Finish().size(), 2 * kThreads);
  EXPECT_EQ(rig.merger().Counters().filter_threads_evicted, 0U);
}

TEST(MergeFilesTest, PastTheFilterThreadsTheOneSilentLongestGoesAndIsCounted) {
  detail::MergeOptions options = test::MillisecondOptions();
  options.max_filter_threads = 2;
  MergeRig rig(options);
  std::int64_t time = kT;
  const auto call = [&](std::uint32_t tid, std::uint64_t routine) {
    Rec made = Filter(time++, {.routine = routine});
    made.record.tid = tid;
    rig.Add(made);
  };
  call(1, 1);
  call(2, 1);
  call(1, 2);  // A repeat: thread 2 is the one silent longest.
  call(3, 1);  // Takes its place.
  call(1, 3);
  EXPECT_EQ(rig.Finish().size(), 3U);
  EXPECT_EQ(rig.merger().Counters().filter_threads_evicted, 1U);
}

}  // namespace
}  // namespace qi::capture
