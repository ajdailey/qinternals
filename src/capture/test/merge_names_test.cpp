// Which name a file's operations have after renames, hard links and the names of the start.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "file_renames.h"
#include "merge_rig.h"
#include "name_table.h"
#include "qi/capture/event.h"
#include "qi/capture/open_objects.h"

namespace qi::capture {
namespace {

using test::FileCreate;
using test::FileEnd;
using test::FileOp;
using test::kKey;
using test::kObject;
using test::kT;
using test::Make;
using test::MergeRig;
using test::Rec;
using test::Row;

constexpr const wchar_t* kPathA = L"\\Device\\Mock\\dir\\a.txt";
constexpr const wchar_t* kPathB = L"\\Device\\Mock\\dir\\b.txt";
constexpr const wchar_t* kLink = L"\\Device\\Mock\\dir\\link.txt";
constexpr std::uint64_t kOther = kObject + 0x100;
constexpr std::int64_t kStep = 2;    // An operation and its completion.
constexpr std::int64_t kInside = 5;  // Inside a rename at kT + 4.
constexpr std::int64_t kLater = 10;  // After four of them.

// A rename through kObject to `target`; without one, as when its path record was lost.
[[nodiscard]] std::vector<Rec> Rename(std::int64_t time, const std::wstring& target) {
  std::vector<Rec> recs{FileOp(Operation::kFileRename, time)};
  if (!target.empty()) {
    recs.push_back(FileOp(Operation::kFileRenamePath, time));
    recs.back().detail = target;
  }
  recs.push_back(FileEnd(time + 1));
  return recs;
}

[[nodiscard]] std::vector<Rec> Write(std::int64_t time, std::uint64_t object) {
  return {FileOp(Operation::kFileWrite, time, {.object = object}), FileEnd(time + 1)};
}

[[nodiscard]] std::vector<Rec> Create(std::int64_t time, std::uint64_t object,
                                      const std::wstring& path) {
  return {FileCreate(time, path, {.object = object}), FileEnd(time + 1)};
}

[[nodiscard]] Rec Map(std::int64_t time) {
  Rec made = Make(Operation::kMapFile, Source::kKernelFile, time);
  made.record.key = kKey;
  return made;
}

[[nodiscard]] std::wstring LastPath(MergeRig& rig) {
  const std::vector<Row> rows = rig.Finish();
  return rows.empty() ? L"no row" : rows.back().path;
}

TEST(MergeNamesTest, ARenameReachesTheFilesOtherHandles) {
  MergeRig rig;
  rig.AddAll(Create(kT, kObject, kPathA));
  rig.AddAll(Create(kT + 2, kOther, L"\\Device\\Mock\\DIR\\A.TXT"));
  rig.AddAll(Rename(kT + 4, kPathB));
  rig.AddAll(Rename(kT + (3 * kStep), kPathA));
  rig.AddAll(Rename(kT + (4 * kStep), kPathB));
  rig.AddAll(Write(kT + kLater, kOther));
  EXPECT_EQ(LastPath(rig), kPathB);
}

TEST(MergeNamesTest, AHardLinksHandleKeepsItsOwnName) {
  MergeRig rig;
  rig.AddAll(Create(kT, kObject, kPathA));
  rig.AddAll(Create(kT + 2, kOther, kLink));
  rig.AddAll(Rename(kT + 4, kPathB));
  rig.AddAll(Write(kT + (3 * kStep), kOther));
  EXPECT_EQ(LastPath(rig), kLink);
  rig.AddAll(Write(kT + (4 * kStep), kObject));
  EXPECT_EQ(LastPath(rig), kPathB) << "the link's operation did not rename the file back";
}

TEST(MergeNamesTest, ARenameWithoutItsPathTakesEveryHandlesName) {
  for (const std::uint64_t object : {kObject, kOther}) {
    MergeRig rig;
    rig.AddAll(Create(kT, kObject, kPathA));
    rig.AddAll(Create(kT + 2, kOther, kPathA));
    rig.AddAll(Rename(kT + 4, {}));
    rig.AddAll(Write(kT + (3 * kStep), object));
    EXPECT_EQ(LastPath(rig), L"") << object;
    rig.Add(Map(kT + (4 * kStep)));
    EXPECT_EQ(LastPath(rig), L"") << "nor has the key";
  }
}

// The object was closed and used again between the start's snapshot and its sessions.
TEST(MergeNamesTest, ANameLearnedSinceTheStartStandsOverTheSnapshots) {
  OpenObjects open;
  open.files.push_back({.object = kOther, .name = kPathA});
  MergeRig rig(test::MillisecondOptions(), open);
  rig.AddAll(Write(kT, kOther));
  EXPECT_EQ(LastPath(rig), kPathA) << "nothing newer is known";
  Rec named = Make(Operation::kFileName, Source::kFile, kT + 2);
  named.record.key = kKey;
  named.name = kPathB;
  rig.Add(named);
  rig.AddAll(Write(kT + 4, kOther));
  EXPECT_EQ(LastPath(rig), kPathB);
}

// The key's name delete was lost: the object that a later record ties to it has the newer name.
TEST(MergeNamesTest, AReusedKeyTakesTheNameOfItsNewerObject) {
  Rec named = Make(Operation::kKernelFileName, Source::kKernelFile, kT);
  named.record.object = kKey;
  named.name = kPathA;
  Rec created = Make(Operation::kKernelFileCreate, Source::kKernelFile, kT + 1);
  created.record.object = kObject;
  created.name = kPathB;
  Rec tie = Make(Operation::kKernelFileOperation, Source::kKernelFile, kT + 2);
  tie.record.object = kObject;
  tie.record.key = kKey;
  MergeRig rig;
  rig.AddAll({named, created, tie, Map(kT + 3)});
  EXPECT_EQ(LastPath(rig), kPathB);
}

// Windows logs the old name's delete and the new name's create inside the rename.
TEST(MergeNamesTest, ARenamesOwnNameDeleteEndsNoName) {
  for (const bool manifest : {true, false}) {
    for (const std::wstring& target : {std::wstring(kPathB), std::wstring()}) {
      Rec deleted = manifest
                        ? Make(Operation::kFileNameDelete, Source::kFile, kT + kInside)
                        : Make(Operation::kKernelFileNameDelete, Source::kKernelFile, kT + kInside);
      (manifest ? deleted.record.key : deleted.record.object) = kKey;
      deleted.name = kPathA;
      std::vector<Rec> rename = Rename(kT + 4, target);
      rename.back().record.time = kT + kInside + 1;
      rename.insert(rename.end() - 1, deleted);
      MergeRig rig;
      rig.AddAll(Create(kT, kObject, kPathA));
      rig.AddAll(Create(kT + 2, kOther, kPathA));
      rig.AddAll(rename);
      rig.AddAll(Write(kT + (4 * kStep), kOther));
      EXPECT_EQ(LastPath(rig), target) << manifest;
      rig.Add(Map(kT + kLater));
      EXPECT_EQ(LastPath(rig), target) << manifest;
    }
  }
}

// The deleted file's key is another file's now, whose name the old renames must not change.
TEST(MergeNamesTest, ADeletedKeysRenamesEndWithIt) {
  Rec deleted = Make(Operation::kFileNameDelete, Source::kFile, kT + (3 * kStep));
  deleted.record.key = kKey;
  deleted.name = kPathB;
  MergeRig rig;
  rig.AddAll(Create(kT, kObject, kPathA));
  rig.AddAll(Create(kT + 2, kOther, kPathA));
  rig.AddAll(Rename(kT + 4, kPathB));
  rig.Add(deleted);
  rig.AddAll(Write(kT + (4 * kStep), kOther));
  EXPECT_EQ(LastPath(rig), kPathA);
}

[[nodiscard]] detail::Name Text(const std::wstring& text) {
  return std::make_shared<const std::wstring>(text);
}

TEST(FileRenamesTest, PastItsLimitsTheOldestRenameGoesAndIsCounted) {
  constexpr std::size_t kOne = std::size_t{4} * sizeof(wchar_t);  // Two names of two characters.
  for (const detail::RenameLimits& limits :
       {detail::RenameLimits{.renames = 2}, detail::RenameLimits{.bytes = 2 * kOne}}) {
    detail::FileRenames renames(limits);
    renames.Add(1, Text(L"a1"), Text(L"b1"), 1);
    renames.Add(2, Text(L"a2"), Text(L"b2"), 2);
    renames.Add(2, Text(L"b2"), Text(L"c2"), 3);
    EXPECT_EQ(renames.evicted(), 1U);
    EXPECT_EQ(*renames.After(1, {.name = Text(L"a1"), .time = 0}).name, L"a1");
    EXPECT_EQ(*renames.After(2, {.name = Text(L"a2"), .time = 0}).name, L"c2");
    EXPECT_EQ(*renames.After(2, {.name = Text(L"a2"), .time = 2}).name, L"a2") << "a later object";
    renames.Add(1, Text(L"x1"), Text(L"y1"), 4);
    EXPECT_EQ(renames.evicted(), 2U);
    EXPECT_EQ(*renames.After(2, {.name = Text(L"b2"), .time = 0}).name, L"c2")
        << "the chain ends at the one that went";
  }
}

}  // namespace
}  // namespace qi::capture
