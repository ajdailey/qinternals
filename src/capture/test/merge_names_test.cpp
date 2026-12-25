// Which name a file's operations have after renames, hard links and the names of the start.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "file_renames.h"
#include "merge_rig.h"
#include "name_table.h"
#include "qi/capture/event.h"
#include "qi/capture/open_objects.h"
#include "unconfirmed_renames.h"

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

// The kernel session's close can come after the other's and give the object its key's name again.
TEST(MergeNamesTest, ACreateWithoutAPathEndsTheObjectsEarlierName) {
  constexpr std::uint64_t kNewKey = kKey + 0x100;
  constexpr std::int64_t kClosed = kT + (2 * kStep);
  constexpr std::int64_t kWritten = kT + (2 * kLater);
  for (const Operation create : {Operation::kFileCreate, Operation::kKernelFileCreate}) {
    MergeRig rig;
    rig.AddAll(Create(kT, kObject, kPathA));
    rig.AddAll(Write(kT + kStep, kObject));
    rig.AddAll({FileOp(Operation::kFileClose, kClosed), FileEnd(kClosed + 1)});
    Rec kernel_close = Make(Operation::kKernelFileOperation, Source::kKernelFile, kClosed + 2);
    kernel_close.record.object = kObject;
    kernel_close.record.key = kKey;
    rig.Add(kernel_close);
    Rec open = Make(create, create == Operation::kFileCreate ? Source::kFile : Source::kKernelFile,
                    kT + kLater);
    open.record.object = kObject;
    rig.Add(open);
    rig.AddAll({FileOp(Operation::kFileWrite, kWritten, {.object = kObject, .key = kNewKey}),
                FileEnd(kWritten + 1)});
    EXPECT_EQ(rig.Finish().back().path, L"");
  }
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

// One file name: the snapshot's object is the same file, and the key's name is an earlier path of
// it or another link's.
TEST(MergeNamesTest, ANameOfTheStartStandsBesideAKeysNameThatDiffersInItsFolder) {
  constexpr const wchar_t* kInstalled = L"\\Device\\Mock\\app\\1.2\\core.dll";
  constexpr const wchar_t* kStaged = L"\\Device\\Mock\\staging\\CORE.dll";
  OpenObjects open;
  open.files.push_back({.object = kObject, .name = kInstalled});
  Rec named = Make(Operation::kFileName, Source::kFile, kT);
  named.record.key = kKey;
  named.name = kStaged;
  MergeRig rig(test::MillisecondOptions(), open);
  rig.Add(named);
  rig.AddAll(Write(kT + 2, kObject));
  EXPECT_EQ(LastPath(rig), kInstalled) << "a rundown's name of the key";
  MergeRig linked(test::MillisecondOptions(), open);
  linked.AddAll(Create(kT, kOther, kStaged));
  linked.AddAll(Write(kT + 2, kObject));
  EXPECT_EQ(LastPath(linked), kInstalled) << "another link opened";
}

TEST(MergeNamesTest, AMoveReachesTheFilesHandlesOfTheStart) {
  constexpr const wchar_t* kMoved = L"\\Device\\Mock\\other\\a.txt";
  OpenObjects open;
  open.files.push_back({.object = kOther, .name = kPathA});
  MergeRig rig(test::MillisecondOptions(), open);
  rig.AddAll(Create(kT, kObject, kPathA));
  rig.AddAll(Rename(kT + 2, kMoved));
  rig.AddAll(Write(kT + 4, kOther));
  EXPECT_EQ(LastPath(rig), kMoved);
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

[[nodiscard]] Rec Name(Operation operation, std::int64_t time, const std::wstring& path) {
  Rec made = Make(operation, Source::kFile, time);
  made.record.key = kKey;
  made.name = path;
  return made;
}

// Opened by its short name, the file is deleted by its long one.
TEST(MergeNamesTest, ADeleteUnderAnotherSpellingEndsTheKeysName) {
  MergeRig rig;
  rig.AddAll(Create(kT, kObject, L"\\Device\\Mock\\dir\\LONGNA~1.TXT"));
  rig.Add(Name(Operation::kFileNameDelete, kT + 2, L"\\Device\\Mock\\dir\\long name.txt"));
  rig.Add(Map(kT + 3));
  EXPECT_EQ(LastPath(rig), L"");
  MergeRig renamed;
  renamed.AddAll(Create(kT, kObject, kPathA));
  renamed.AddAll(Rename(kT + 2, kPathB));
  renamed.Add(
      Name(Operation::kFileNameDelete, kT + kInside, L"\\Device\\Mock\\dir\\long name.txt"));
  renamed.Add(Map(kT + kLater));
  EXPECT_EQ(LastPath(renamed), L"") << "after the rename's completion";
}

// The old name's delete, inside the rename, has the long name of a file opened by its short one.
TEST(MergeNamesTest, ARenamesDeleteUnderAnotherSpellingEndsNoName) {
  std::vector<Rec> rename = Rename(kT + 2, kPathB);
  rename.back().record.time = kT + kInside;
  rename.insert(rename.end() - 1, Name(Operation::kFileNameDelete, kT + 4, kPathA));
  MergeRig rig;
  rig.AddAll(Create(kT, kObject, L"\\Device\\Mock\\dir\\A~1.TXT"));
  rig.AddAll(rename);
  rig.Add(Map(kT + kLater));
  EXPECT_EQ(LastPath(rig), kPathB);
}

// The names of a rename whose completion the session lost: `next` is the key's next name.
[[nodiscard]] std::vector<Rec> LostRename(const std::wstring& next) {
  std::vector<Rec> recs = Create(kT, kObject, kPathA);
  const std::vector<Rec> other = Create(kT + 2, kOther, kPathA);
  recs.insert(recs.end(), other.begin(), other.end());
  std::vector<Rec> rename = Rename(kT + 4, kPathB);
  rename.back() = Name(Operation::kFileNameDelete, kT + kInside, kPathA);
  recs.insert(recs.end(), rename.begin(), rename.end());
  recs.push_back(Name(Operation::kFileName, kT + kInside + 1, next));
  return recs;
}

TEST(MergeNamesTest, ARenameWithoutItsCompletionIsAppliedByTheKeysNextName) {
  for (const std::uint64_t object : {kObject, kOther}) {
    MergeRig rig;
    rig.AddAll(LostRename(kPathB));
    rig.AddAll(Write(kT + kLater, object));
    EXPECT_EQ(LastPath(rig), kPathB) << object;
  }
}

TEST(MergeNamesTest, ARenameWithoutItsCompletionIsDroppedByAnotherName) {
  MergeRig rig;
  rig.AddAll(LostRename(kLink));
  rig.Add(Name(Operation::kFileName, kT + (4 * kStep), kPathB));
  rig.AddAll(Write(kT + kLater, kOther));
  EXPECT_EQ(LastPath(rig), kPathA) << "the key was used again: the rename may have failed";
}

// Until the key's next name the rename is open: its old name's delete is its own.
TEST(MergeNamesTest, ALostRenamesOldNameStaysWithTheKeyPastItsDelete) {
  std::vector<Rec> recs = LostRename(kPathB);
  recs.pop_back();  // The key's next name.
  MergeRig rig;
  rig.AddAll(recs);
  rig.Add(Map(kT + kInside + 1));
  EXPECT_EQ(LastPath(rig), kPathA);
}

// Both sessions report the old name's delete and the new name.
TEST(MergeNamesTest, ARenameWithoutItsCompletionOutlastsBothSessionsDeletes) {
  for (const std::uint64_t object : {kObject, kOther}) {
    std::vector<Rec> recs = LostRename(kPathB);
    Rec name = Make(Operation::kKernelFileName, Source::kKernelFile, kT + kInside + 1);
    name.record.object = kKey;
    name.name = kPathB;
    Rec deleted = Make(Operation::kKernelFileNameDelete, Source::kKernelFile, kT + kInside);
    deleted.record.object = kKey;
    deleted.name = kPathA;
    recs.insert(recs.end() - 1, deleted);
    recs.push_back(name);
    MergeRig rig;
    rig.AddAll(recs);
    rig.AddAll(Write(kT + kLater, object));
    EXPECT_EQ(LastPath(rig), kPathB) << object;
  }
}

[[nodiscard]] detail::Name Text(const std::wstring& text) {
  return std::make_shared<const std::wstring>(text);
}

TEST(FileRenamesTest, PastItsLimitsTheOldestRenameGoesAndIsCounted) {
  constexpr std::size_t kOne = std::size_t{4} * sizeof(wchar_t);  // Two names of two characters.
  for (const detail::RenameLimits& limits :
       {detail::RenameLimits{.renames = 2}, detail::RenameLimits{.bytes = 2 * kOne}}) {
    detail::FileRenames renames(limits);
    renames.Add({.key = 1, .from = Text(L"a1"), .to = Text(L"b1"), .time = 1});
    renames.Add({.key = 2, .from = Text(L"a2"), .to = Text(L"b2"), .time = 2});
    renames.Add({.key = 2, .from = Text(L"b2"), .to = Text(L"c2"), .time = 3});
    EXPECT_EQ(renames.evicted(), 1U);
    EXPECT_EQ(*renames.After(1, {.name = Text(L"a1"), .time = 0}).name, L"a1");
    EXPECT_EQ(*renames.After(2, {.name = Text(L"a2"), .time = 0}).name, L"c2");
    EXPECT_EQ(*renames.After(2, {.name = Text(L"a2"), .time = 2}).name, L"a2") << "a later object";
    renames.Add({.key = 1, .from = Text(L"x1"), .to = Text(L"y1"), .time = 4});
    EXPECT_EQ(renames.evicted(), 2U);
    EXPECT_EQ(*renames.After(2, {.name = Text(L"b2"), .time = 0}).name, L"c2")
        << "the chain ends at the one that went";
  }
}

TEST(UnconfirmedRenamesTest, OneRenameAKeyAndPastTheirLimitTheOldestGoesAndIsCounted) {
  constexpr std::uint64_t kKeys = detail::UnconfirmedRenames::kMost + 1;
  detail::UnconfirmedRenames renames;
  for (std::uint64_t key = 1; key <= kKeys; ++key) {
    renames.Add({.key = key, .from = {}, .to = Text(L"old")});
    renames.Add({.key = key, .from = {}, .to = Text(L"new")});
  }
  EXPECT_EQ(renames.evicted(), 1U);
  EXPECT_FALSE(renames.Take(1).has_value());
  const std::optional<detail::FileRename> last = renames.Take(kKeys);
  EXPECT_EQ(*last.value_or(detail::FileRename{.from = {}, .to = Text(L"none")}).to, L"new");
  EXPECT_FALSE(renames.Take(kKeys).has_value());
  EXPECT_EQ(renames.RetainedBytes(),
            (kKeys - 2) * (sizeof(detail::FileRename) + (3 * sizeof(wchar_t))));
}

}  // namespace
}  // namespace qi::capture
