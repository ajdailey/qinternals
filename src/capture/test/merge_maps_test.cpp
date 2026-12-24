// The name of a view mapped before its file's first operation, from the records still held.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "merge_rig.h"
#include "qi/capture/event.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "qi/etw/classic_events.h"

namespace qi::capture {
namespace {

using test::BothOrders;
using test::FileCreate;
using test::FileEnd;
using test::FileIds;
using test::FileOp;
using test::kKey;
using test::kObject;
using test::kT;
using test::kWindow;
using test::Make;
using test::MergeRig;
using test::Rec;
using test::Row;

constexpr const wchar_t* kPathA = L"\\Device\\Mock\\dir\\a.dll";
constexpr const wchar_t* kPathB = L"\\Device\\Mock\\dir\\b.dll";
constexpr std::uint64_t kOther = kObject + 0x100;
constexpr std::int64_t kMapTime = kT + 10;
constexpr std::int64_t kBetween = kT + 15;
constexpr std::int64_t kShown = kT + 20;
constexpr std::int64_t kAfter = kT + 25;

[[nodiscard]] Rec Kernel(Operation operation, std::int64_t time) {
  return Make(operation, Source::kKernelFile, time);
}

[[nodiscard]] Rec Map(std::int64_t time, Operation operation = Operation::kMapFile) {
  Rec made = Kernel(operation, time);
  made.record.key = kKey;
  return made;
}

// The kernel session's record of an operation, which shows its object's file key.
[[nodiscard]] Rec Shown(std::int64_t time, const FileIds& ids = {}) {
  Rec made = Kernel(Operation::kKernelFileOperation, time);
  made.record.object = ids.object;
  made.record.key = ids.key;
  made.record.info = etw::file_io::kFirstOperation;
  return made;
}

[[nodiscard]] Rec Closed(std::int64_t time, const FileIds& ids = {}) {
  Rec made = Shown(time, ids);
  made.record.info = etw::file_io::kClose;
  return made;
}

[[nodiscard]] Rec Opened(std::int64_t time, const std::wstring& path) {
  Rec made = Kernel(Operation::kKernelFileCreate, time);
  made.record.object = kObject;
  made.name = path;
  return made;
}

// A name record of kKey.
[[nodiscard]] Rec KeyName(Operation operation, std::int64_t time, const std::wstring& path) {
  Rec made = Kernel(operation, time);
  made.record.object = kKey;
  made.name = path;
  return made;
}

// A create of kPathA without a file key, as Windows logs it, then `after`.
[[nodiscard]] std::vector<Rec> Created(const std::vector<Rec>& after) {
  std::vector<Rec> recs{FileCreate(kT, kPathA, {.key = 0}), FileEnd(kT + 1)};
  recs.insert(recs.end(), after.begin(), after.end());
  return recs;
}

// The path of the only map row.
[[nodiscard]] std::wstring MapPath(const std::vector<Row>& rows) {
  const auto is_map = [](const Row& row) { return row.event.kind == EventKind::kFileMap; };
  EXPECT_EQ(std::ranges::count_if(rows, is_map), 1);
  const auto map = std::ranges::find_if(rows, is_map);
  return map != rows.end() ? map->path : L"no row";
}

TEST(MergeMapsTest, AMapTakesTheNameOfTheObjectThatLaterShowsItsKey) {
  EXPECT_EQ(MapPath(BothOrders(Created({Map(kMapTime), Shown(kShown)}))), kPathA);
  const std::vector<Row> rows =
      BothOrders(Created({Map(kMapTime, Operation::kUnmapFile), Shown(kShown)}));
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(1).event.kind, EventKind::kFileUnmap);
  EXPECT_EQ(rows.at(1).path, kPathA);
}

TEST(MergeMapsTest, WhatFollowsTheOperationChangesNothing) {
  EXPECT_EQ(MapPath(BothOrders(
                Created({Map(kMapTime), Shown(kShown), Closed(kAfter), Opened(kAfter + 1, kPathB),
                         KeyName(Operation::kKernelFileNameDelete, kAfter + 2, kPathA)}))),
            kPathA);
}

TEST(MergeMapsTest, AnObjectCreatedAfterTheMapDoesNotNameIt) {
  EXPECT_EQ(MapPath(BothOrders({Map(kMapTime), FileCreate(kBetween, kPathA, {.key = 0}),
                                FileEnd(kBetween + 1), Opened(kBetween, kPathA), Shown(kShown)})),
            L"");
  // An older object that shows the key after it does.
  EXPECT_EQ(MapPath(BothOrders(
                Created({Map(kMapTime), Shown(kShown, {.object = kOther}), Shown(kAfter)}))),
            kPathA);
}

TEST(MergeMapsTest, AnObjectClosedOrUsedAgainInBetweenDoesNotNameIt) {
  EXPECT_EQ(
      MapPath(BothOrders(Created({Map(kMapTime), Closed(kBetween, {.key = 0}), Shown(kShown)}))),
      L"");
  EXPECT_EQ(MapPath(BothOrders(Created({Map(kMapTime), Opened(kBetween, kPathB), Shown(kShown)}))),
            L"");
  EXPECT_EQ(MapPath(BothOrders(Created({Map(kMapTime), Closed(kBetween, {.key = kKey + 0x100}),
                                        Opened(kBetween + 1, kPathB), Closed(kBetween + 2),
                                        Opened(kBetween + 3, kPathA), Shown(kShown)}))),
            L"");
}

TEST(MergeMapsTest, AKeyUsedAgainInBetweenLeavesTheMapUnnamed) {
  for (const Rec& between : {KeyName(Operation::kKernelFileNameDelete, kBetween, kPathA),
                             KeyName(Operation::kKernelFileName, kBetween, kPathB)}) {
    EXPECT_EQ(MapPath(BothOrders(Created({Map(kMapTime), between, Shown(kShown)}))), L"");
  }
  EXPECT_EQ(MapPath(BothOrders(Created(
                {Map(kMapTime), KeyName(Operation::kKernelFileName, kBetween, kPathA),
                 KeyName(Operation::kKernelFileName, kBetween + 1, kPathB),
                 KeyName(Operation::kKernelFileName, kBetween + 2, kPathA), Shown(kShown)}))),
            L"");
  EXPECT_EQ(MapPath(BothOrders(Created(
                {Map(kMapTime),
                 KeyName(Operation::kKernelFileName, kBetween, L"\\Device\\Mock\\DIR\\A.DLL"),
                 Shown(kShown)}))),
            kPathA)
      << "the key's own name";
}

// The dropped records can hold a close: anywhere between the marker and the record before it in
// its channel, which can be older than the map.
TEST(MergeMapsTest, AGapFromTheCreateToTheOperationLeavesTheMapUnnamed) {
  for (const Channel lossy : {Channel::kManifest, Channel::kKernel}) {
    for (const std::int64_t time : {kT + 5, kBetween, kAfter}) {
      MergeRig rig;
      Rec marker = Make(Operation::kThreadStart, Source::kProcess, time);
      marker.channel = lossy;
      rig.AddAll(Created({Map(kMapTime), Shown(kShown)}));
      rig.Add(marker, 1);
      EXPECT_EQ(MapPath(rig.Finish()), L"") << time;
    }
  }
  MergeRig rig;
  rig.Add(Make(Operation::kThreadStart, Source::kProcess, kT - 1), 1);
  rig.AddAll(Created({Map(kMapTime), Shown(kShown)}));
  EXPECT_EQ(MapPath(rig.Finish()), kPathA) << "a gap before the create";
}

// The snapshot's object can have been closed and used again before the sessions started.
TEST(MergeMapsTest, AnObjectOfTheStartDoesNotNameAMap) {
  OpenObjects open;
  open.files.push_back({.object = kObject, .name = kPathA});
  MergeRig rig(test::MillisecondOptions(), open);
  rig.AddAll({Map(kMapTime), Shown(kShown), Map(kAfter)});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).path, L"");
  EXPECT_EQ(rows.at(1).path, kPathA);
}

TEST(MergeMapsTest, AMapHasTheNameBeforeALaterRename) {
  Rec target = FileOp(Operation::kFileRenamePath, kBetween);
  target.detail = kPathB;
  const std::vector<Row> rows =
      BothOrders(Created({Map(kMapTime), FileOp(Operation::kFileRename, kBetween), target,
                          FileEnd(kBetween + 1), Shown(kShown), Map(kAfter)}));
  ASSERT_EQ(rows.size(), 4U);
  EXPECT_EQ(rows.at(1).path, kPathA);
  EXPECT_EQ(rows.at(3).path, kPathB);
}

TEST(MergeMapsTest, AnOperationNamesAMapOnlyWhileItIsHeld) {
  for (const std::int64_t stored_until : {kMapTime - 1, kMapTime}) {
    MergeRig rig;
    rig.AddAll(Created({Map(kMapTime)}));
    static_cast<void>(rig.merger().Advance(stored_until + kWindow));
    rig.AddAll({Shown(kMapTime + kWindow - 1), Map(kMapTime + kWindow)});
    const std::vector<Row> rows = rig.Finish();
    ASSERT_EQ(rows.size(), 3U);
    EXPECT_EQ(rows.at(1).path, stored_until < kMapTime ? kPathA : L"");
    EXPECT_EQ(rows.at(2).path, kPathA);
  }
}

// A late map comes after records that can have ended its file's names.
TEST(MergeMapsTest, ALateMapTakesNoName) {
  MergeRig rig;
  rig.AddAll(Created({Shown(kShown + kWindow)}));
  static_cast<void>(rig.merger().Advance(kT + 1 + kWindow));
  rig.Add(Map(kT));
  const std::vector<Row> rows = rig.Finish();
  EXPECT_TRUE(rows.back().Has(event_flag::kLate));
  EXPECT_EQ(MapPath(rows), L"");
}

TEST(MergeMapsTest, TheSearchEndsAfterItsMostRecords) {
  constexpr std::int64_t kMost = 256;
  std::vector<Rec> recs = Created({});
  for (std::int64_t i = 0; i <= kMost; ++i) {
    recs.push_back(Map(kMapTime + i));
  }
  recs.push_back(Shown(kMapTime + kMost + 1));
  const std::vector<Row> rows = BothOrders(recs);
  ASSERT_EQ(rows.size(), static_cast<std::size_t>(kMost) + 2);
  EXPECT_EQ(rows.at(1).path, L"");
  EXPECT_EQ(rows.at(2).path, kPathA);
  EXPECT_EQ(rows.back().path, kPathA);
}

}  // namespace
}  // namespace qi::capture
