// Registry keys named by their control blocks. One time unit is a microsecond.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "block_names.h"
#include "container_processes.h"
#include "key_blocks.h"
#include "merge_rig.h"
#include "operation_pairs.h"
#include "qi/capture/event.h"
#include "qi/capture/key_block_names.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "registry_records.h"

namespace qi::capture {
namespace {

using test::Make;
using test::MergeRig;
using test::Rec;
using test::RegistryOp;
using test::Row;

constexpr std::int64_t kSecond = 1'000'000;
constexpr std::int64_t kWindow = 2 * kSecond;
constexpr std::int64_t kT = 10 * kSecond;
constexpr std::int64_t kApart = 1000;  // Far from any other pair.
constexpr std::int64_t kLater = kT + (4 * kApart);
constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'1000;
constexpr std::uint64_t kBelow = 0xFFFF'B000'0000'2000;
constexpr std::uint64_t kBlock = 0xFFFF'C000'0000'1000;
constexpr std::uint64_t kOtherBlock = 0xFFFF'C000'0000'2000;
constexpr const wchar_t* kName = L"\\REGISTRY\\MACHINE\\MOCK";
constexpr const wchar_t* kOther = L"\\REGISTRY\\MACHINE\\OTHER";
constexpr const wchar_t* kCopy = L"\\REGISTRY\\WC\\MOCK";

using BlockAt = detail::BlockNames::BlockAt;

[[nodiscard]] detail::MergeOptions Microseconds() {
  detail::MergeOptions options;
  options.frequency = kSecond;
  return options;
}

[[nodiscard]] Rec Block(Operation operation, const BlockAt& at, std::wstring name = {}) {
  Rec made = Make(operation, Source::kKernelRegistry, at.time);
  made.record.object = at.block;
  made.name = std::move(name);
  return made;
}
[[nodiscard]] Rec Created(std::int64_t time, std::uint64_t block, std::wstring name) {
  return Block(Operation::kKcbName, {.block = block, .time = time}, std::move(name));
}
// The kernel session's event of `rec`, `after` it.
[[nodiscard]] Rec KernelOf(const Rec& rec, std::uint64_t block, std::int64_t after = 2) {
  Rec made = Block(Operation::kKcbOperation, {.block = block, .time = rec.record.time + after});
  made.record.info = detail::ClassicOpcode(rec.record.operation);
  return made;
}
[[nodiscard]] Rec Query(std::int64_t time, std::uint64_t object = kKeyObject) {
  return RegistryOp(Operation::kRegQueryKey, time, {.object = object});
}
struct Opened {
  std::uint64_t object = kBelow;
  std::uint64_t base = kKeyObject;
};
[[nodiscard]] Rec Open(std::int64_t time, std::wstring name, const Opened& key = {}) {
  Rec made = RegistryOp(Operation::kRegOpenKey, time, {.object = key.object});
  made.record.key = key.base;
  made.name = std::move(name);
  return made;
}
[[nodiscard]] Rec Close(std::int64_t time, std::uint64_t object = kKeyObject) {
  return RegistryOp(Operation::kRegCloseKey, time, {.object = object});
}
// Each record with its kernel event of `block`.
[[nodiscard]] std::vector<Rec> On(std::uint64_t block, const std::vector<Rec>& recs) {
  std::vector<Rec> both;
  for (const Rec& rec : recs) {
    both.push_back(rec);
    both.push_back(KernelOf(rec, block));
  }
  return both;
}

class MergeKeyBlocksTest : public ::testing::Test {
 public:
  // The rows' paths, once everything is stored.
  [[nodiscard]] std::vector<std::wstring> Paths() {
    std::vector<std::wstring> paths;
    for (const Row& row : rig_.Finish()) {
      paths.push_back(row.path);
      EXPECT_EQ(row.Has(event_flag::kPartialPath),
                !row.path.empty() && !detail::IsWholeKey(row.path));
    }
    return paths;
  }
  using Texts = std::vector<std::wstring>;

  MergeRig rig_{Microseconds()};
};

TEST_F(MergeKeyBlocksTest, AnOpenBelowAKeyNamesItInTheRowsBeforeItToo) {
  rig_.Add(Created(1, kBlock, kName));
  rig_.Add(Query(kT));
  rig_.AddAll(On(kBlock, {Open(kT + kApart, L"Sub")}));
  rig_.Add(Query(kT + (2 * kApart), kBelow));
  const std::wstring below = std::wstring(kName) + L"\\Sub";
  EXPECT_EQ(Paths(), (Texts{kName, below, below}));
}

TEST_F(MergeKeyBlocksTest, OfTheOtherOperationsTwoHaveToAgree) {
  rig_.Add(Created(1, kBlock, kName));
  rig_.AddAll(On(kBlock, {Query(kT)}));
  EXPECT_EQ(Paths(), Texts{L""});
  rig_.AddAll(On(kBlock, {Query(kT + kApart)}));
  EXPECT_EQ(Paths().back(), kName);
}

// Its event has the block of another key: the one its name begins at.
TEST_F(MergeKeyBlocksTest, AnOpenByAWholeNameTellsNothingOfItsBase) {
  rig_.Add(Created(1, kBlock, kName));
  rig_.AddAll(On(kBlock, {Open(kT, kOther), Open(kT + kApart, kOther)}));
  rig_.Add(Query(kT + (2 * kApart)));
  EXPECT_EQ(Paths().back(), L"");
  EXPECT_EQ(rig_.merger().key_block_counts().two_blocks, 0U);
}

// The relative opens have no event of their own near.
TEST_F(MergeKeyBlocksTest, AnOpenByAWholeNameSharesItsEventWithNoneOfItsBase) {
  rig_.Add(Created(1, kBlock, kName));
  for (const std::int64_t time : {kT, kT + kApart}) {
    rig_.Add(Open(time, L"Sub"));
    rig_.AddAll(On(kBlock, {Open(time + 1, kOther)}));
  }
  rig_.Add(Query(kT + (2 * kApart)));
  EXPECT_EQ(Paths().back(), L"");
}

TEST_F(MergeKeyBlocksTest, TwoCandidatesNameNothing) {
  rig_.Add(Created(1, kBlock, kName));
  const Rec open = Open(kT, L"Sub");
  rig_.AddAll({open, KernelOf(open, kBlock), KernelOf(open, kOtherBlock, 3)});
  EXPECT_EQ(Paths(), Texts{L"Sub"});
}

constexpr int kBurst = 100;
// `count` queries on `object`, kNear from each other, each with its kernel event of `block`.
struct Burst {
  std::int64_t from = kT;
  std::uint64_t block = kBlock;
  int count = kBurst;
  std::uint64_t object = kKeyObject;
};
constexpr std::int64_t kNear = 5;
[[nodiscard]] std::vector<Rec> Queries(const Burst& burst) {
  std::vector<Rec> recs;
  recs.reserve(static_cast<std::size_t>(burst.count));
  for (int i = 0; i < burst.count; ++i) {
    recs.push_back(Query(burst.from + (i * kNear), burst.object));
  }
  return On(burst.block, recs);
}

TEST_F(MergeKeyBlocksTest, ABurstNamesItsKeyOnceItIsLongEnoughForTwoAnswers) {
  constexpr std::int64_t kSpan = 100;  // OperationPairs::span
  constexpr int kEnough = (2 * kSpan / kNear) + 2;
  for (const int count : {kEnough - 1, kEnough}) {
    MergeRig rig(Microseconds());
    rig.Add(Created(1, kBlock, kName));
    rig.AddAll(Queries({.count = count}));
    const std::vector<Row> rows = rig.Finish();
    EXPECT_EQ(rows.front().path, count == kEnough ? kName : L"");
    EXPECT_EQ(rows.back().path, count == kEnough ? kName : L"");
  }
}

// The key's own events and the other key's records are missing.
TEST_F(MergeKeyBlocksTest, MoreKernelEventsThanRecordsNameNothing) {
  rig_.AddAll({Created(1, kBlock, kName), Created(1, kOtherBlock, kOther)});
  for (const std::int64_t time : {kT, kT + kApart}) {
    const Rec first = Query(time);
    rig_.AddAll({first, Query(time + kNear)});
    for (const std::int64_t after : {1, 2, 3}) {
      rig_.Add(KernelOf(first, kOtherBlock, after));
    }
  }
  EXPECT_EQ(Paths(), Texts(4));
}

TEST_F(MergeKeyBlocksTest, TwoBurstsInARowHaveEachTheirKeysName) {
  constexpr int kCount = 100;
  rig_.AddAll({Created(1, kBlock, kName), Created(1, kOtherBlock, kOther)});
  rig_.AddAll(Queries({.count = kCount}));
  rig_.AddAll(Queries(
      {.from = kT + (kCount * kNear), .block = kOtherBlock, .count = kCount, .object = kBelow}));
  const std::vector<std::wstring> paths = Paths();
  ASSERT_EQ(paths.size(), 2U * kCount);
  for (int i = 0; i < 2 * kCount; ++i) {
    EXPECT_EQ(paths.at(static_cast<std::size_t>(i)), i < kCount ? kName : kOther) << i;
  }
  EXPECT_EQ(rig_.merger().key_block_counts().two_blocks, 0U);
}

// One address, two keys within a burst. The first key's last operation lost its kernel event, so
// all near it are the second key's.
TEST_F(MergeKeyBlocksTest, NextToAChangeOfTheKeyABurstTellsNothing) {
  for (const bool behind : {false, true}) {
    MergeRig rig(Microseconds());
    rig.AddAll({Created(1, kBlock, kName), Created(1, kOtherBlock, kOther)});
    rig.AddAll(On(kBlock, {Query(kT - kApart)}));  // One of the two answers it needs.
    rig.Add(Query(kT));
    const Rec close = Close(kT + 1);
    if (!behind) {
      rig.Add(close);
    }
    rig.AddAll(Queries({.from = kT + 2, .block = kOtherBlock}));
    if (behind) {
      rig.merger().Advance(kT + kSecond);  // The operations count already.
      rig.Add(close);
    }
    const std::vector<Row> rows = rig.Finish();
    EXPECT_EQ(rows.at(0).path, L"") << behind;
    EXPECT_EQ(rows.at(1).path, L"") << behind;
    EXPECT_EQ(rows.back().path, behind ? L"" : kOther);
    EXPECT_EQ(rig.merger().key_block_counts().two_blocks, behind ? 1U : 0U);
  }
}

// The close's row is stored before the operation behind it is looked at.
TEST_F(MergeKeyBlocksTest, AChangeStaysKnownForTheOperationsNearIt) {
  rig_.AddAll({Created(1, kBlock, kName), Close(kT), Query(kT + 1)});
  rig_.merger().Advance(kT + kWindow);
  rig_.AddAll(On(kBlock, {Query(kT + 2), Query(kT + 3), Query(kT + kApart)}));
  rig_.Add(KernelOf(Query(kT + 1), kBlock));
  EXPECT_EQ(Paths().back(), L"") << "one answer of its own";
}

TEST_F(MergeKeyBlocksTest, AKeyWithTwoBlocksLosesItsNameAndIsCountedOnce) {
  rig_.AddAll({Created(1, kBlock, kName), Created(1, kOtherBlock, kOther)});
  rig_.AddAll(On(kBlock, {Query(kT), Query(kT + kApart)}));
  EXPECT_EQ(Paths(), (Texts{kName, kName}));
  const std::int64_t later = kT + kSecond;
  rig_.AddAll(On(kOtherBlock, {Query(later), Query(later + kApart), Query(later + (2 * kApart))}));
  rig_.AddAll(On(kBlock, {Query(later + (3 * kApart))}));
  EXPECT_EQ(Paths(), (Texts{kName, kName, L"", L"", L"", L""}));
  EXPECT_EQ(rig_.merger().key_block_counts().two_blocks, 1U);
}

TEST_F(MergeKeyBlocksTest, AnOpenDecidesAgainstOtherOperations) {
  rig_.AddAll({Created(1, kBlock, kName), Created(1, kOtherBlock, kOther)});
  rig_.AddAll(On(kOtherBlock, {Query(kT), Query(kT + kApart)}));
  EXPECT_EQ(Paths(), (Texts{kOther, kOther}));
  rig_.AddAll(On(kBlock, {Open(kT + (2 * kApart), L"Sub")}));
  rig_.Add(Query(kT + (3 * kApart)));
  EXPECT_EQ(Paths().back(), kName);
}

TEST_F(MergeKeyBlocksTest, AReusedObjectHasTheNameOfItsOwnBlockOnly) {
  rig_.AddAll({Created(1, kBlock, kName), Created(1, kOtherBlock, kOther)});
  rig_.AddAll(On(kBlock, {Query(kT), Query(kT + kApart), Close(kT + (2 * kApart))}));
  rig_.Add(Query(kT + (3 * kApart)));
  rig_.AddAll({Open(kT + (4 * kApart), L"Sub", {.object = kKeyObject, .base = kBelow}),
               Query(kLater + kApart)});
  rig_.AddAll(On(kOtherBlock, {Query(kLater + (2 * kApart)), Query(kLater + (3 * kApart))}));
  EXPECT_EQ(Paths(), (Texts{kName, kName, kName, L"", L"Sub", kOther, kOther, kOther}));
  EXPECT_EQ(rig_.merger().key_block_counts().two_blocks, 0U);
}

// The old key's pairs came, then its close and the next open, from another processor's buffer.
TEST_F(MergeKeyBlocksTest, AChangeThatComesBehindItsKeysPairsVoidsThem) {
  rig_.AddAll({Created(1, kBlock, kName), Query(kT - 1)});
  rig_.AddAll(On(kBlock, {Query(kT + kApart), Query(kT + (2 * kApart))}));
  rig_.merger().Advance(kT + kSecond);
  rig_.Add(Open(kT, L"Sub", {.object = kKeyObject, .base = 0}));
  EXPECT_EQ(Paths(), (Texts{L"", L"Sub", L"Sub", L"Sub"})) << "the first row is another key's";
}

TEST_F(MergeKeyBlocksTest, ALateOpenVoidsTheNameToo) {
  rig_.Add(Created(1, kBlock, kName));
  rig_.AddAll(On(kBlock, {Query(kT), Query(kT + kApart)}));
  EXPECT_EQ(Paths().back(), kName);
  rig_.Add(Open(kT + 1, L"Sub", {.object = kKeyObject, .base = 0}));
  rig_.AddAll(On(kBlock, {Query(kT + (2 * kApart))}));
  EXPECT_EQ(Paths().back(), L"") << "one operation since";
  rig_.AddAll(On(kBlock, {Query(kT + (3 * kApart))}));
  EXPECT_EQ(Paths().back(), kName);
}

TEST_F(MergeKeyBlocksTest, AReusedBlocksNameCountsFromItsCreate) {
  rig_.AddAll({Created(1, kBlock, kName),
               Block(Operation::kKcbNameDelete, {.block = kBlock, .time = kT}),
               Created(kT + (2 * kApart), kBlock, kOther)});
  rig_.Add(Query(kT + kApart));
  rig_.AddAll(On(kBlock, {Open(kT + (3 * kApart), L"Sub")}));
  EXPECT_EQ(Paths(), (Texts{L"", std::wstring(kOther) + L"\\Sub"}))
      << "the row before the create is not that key's";
}

TEST_F(MergeKeyBlocksTest, AWholeNameStaysUnlessTheKeyIsAContainers) {
  for (const wchar_t* block_name : {kOther, kCopy, L"\\Registry\\Machine\\Mock"}) {
    MergeRig rig(Microseconds());
    rig.Add(Created(1, kBlock, block_name));
    rig.Add(Open(kT, kName, {.object = kKeyObject, .base = 0}));
    rig.AddAll(On(kBlock, {Query(kT + kApart), Query(kT + (2 * kApart))}));
    const std::vector<Row> rows = rig.Finish();
    EXPECT_EQ(rows.at(0).path, kName) << "the name asked for";
    EXPECT_EQ(rows.at(1).path, block_name == kCopy ? kCopy : kName);
    EXPECT_EQ(rows.at(2).path, block_name == kCopy ? kCopy : kName);
    EXPECT_EQ(rig.merger().key_block_counts().differing, block_name == kOther ? 1U : 0U)
        << "once a key, case aside";
  }
}

// The object's close and its next open are among the lost.
TEST_F(MergeKeyBlocksTest, TheNextKeysBlockReplacesAWholeNameFromBeforeMissingRecords) {
  for (const bool marked : {false, true}) {
    const std::int64_t gap = kT + kSecond;
    const std::int64_t after = gap + kWindow;
    MergeRig rig(Microseconds());
    rig.Add(Created(1, kBlock, kName));
    rig.AddAll(On(kBlock, {Query(kT), Query(kT + kApart)}));
    EXPECT_EQ(rig.Finish().back().path, kName);
    if (marked) {
      rig.Add(RegistryOp(Operation::kRegQueryKey, gap, {.object = kBelow}), 1);
    } else {
      rig.merger().LostUpTo(gap);
    }
    rig.Add(Created(after, kOtherBlock, kOther));
    rig.Add(Query(after));
    const Row stale = rig.Finish().back();
    EXPECT_EQ(stale.path, kName) << "until its block is certain";
    EXPECT_TRUE(stale.Has(event_flag::kNameBeforeGap)) << marked;
    rig.AddAll(On(kOtherBlock, {Query(after + kApart), Query(after + (2 * kApart))}));
    const Row named = rig.Finish().back();
    EXPECT_EQ(named.path, kOther) << marked;
    EXPECT_EQ(named.Has(event_flag::kNameBeforeGap), marked) << "for its process's name";
    EXPECT_EQ(rig.merger().key_block_counts().differing, 0U);
  }
}

// No open or close of a key is among those: the name an open gave is still its key's.
TEST_F(MergeKeyBlocksTest, AGapOfTheKernelSessionLeavesAWholeName) {
  const std::int64_t after = kT + kSecond + kWindow;
  rig_.Add(Open(kT, kName, {.object = kKeyObject, .base = 0}));
  rig_.Add(Created(kT + kSecond, kBlock, kName), 1);
  rig_.Add(Created(after, kOtherBlock, kOther));
  rig_.AddAll(On(kOtherBlock, {Query(after), Query(after + kApart)}));
  EXPECT_EQ(Paths().back(), kName);
}

TEST_F(MergeKeyBlocksTest, AnOperationInTheWindowsLastQuarterIsNotUsedYet) {
  for (const std::int64_t before : {kWindow / 4, (kWindow / 4) - 1}) {
    MergeRig rig(Microseconds());
    rig.Add(Created(1, kBlock, kName));
    rig.Add(Query(kT));
    rig.AddAll(On(kBlock, {Open(kT + kWindow - before, L"Sub")}));
    rig.merger().Advance(kT + kWindow);
    ASSERT_EQ(rig.Rows().size(), 1U);
    EXPECT_EQ(rig.Rows().front().path, before == kWindow / 4 ? kName : L"");
  }
}

TEST_F(MergeKeyBlocksTest, ALateKernelEventChangesNoRowAndNamesTheNext) {
  rig_.Add(Created(1, kBlock, kName));
  const Rec open = Open(kT, L"Sub");
  rig_.Add(open);
  EXPECT_EQ(Paths(), Texts{L"Sub"});
  rig_.Add(KernelOf(open, kBlock));
  rig_.Add(Query(kT + kApart));
  EXPECT_EQ(Paths(), (Texts{L"Sub", L""}));
  rig_.AddAll(On(kBlock, {Open(kT + (2 * kApart), L"Sub")}));
  EXPECT_EQ(Paths().back(), std::wstring(kName) + L"\\Sub");
}

// A create or delete, an open or close can be among the lost: only what comes a window later is
// certain again.
TEST_F(MergeKeyBlocksTest, AGapInEitherChannelEndsWhatWasKnown) {
  for (const Channel channel : {Channel::kKernel, Channel::kManifest}) {
    const std::int64_t gap = kT + (2 * kApart);
    const std::int64_t after = gap + kWindow;
    MergeRig rig(Microseconds());
    rig.Add(Created(1, kBlock, kName));
    rig.AddAll(On(kBlock, {Open(kT, L"Sub")}));
    Rec marker = channel == Channel::kKernel
                     ? Created(gap, kOtherBlock, kOther)
                     : RegistryOp(Operation::kRegQueryKey, gap, {.object = kBelow});
    rig.Add(marker, 1);
    for (const std::int64_t time : {after - 1, after}) {
      Rec open = Open(time, L"Sub", {.object = kBelow, .base = kBelow + 1});
      open.record.tid = static_cast<std::uint32_t>(time);  // Neither is a candidate for the other.
      Rec event = KernelOf(open, kBlock);
      event.record.tid = open.record.tid;
      rig.AddAll({open, event});
    }
    std::vector<std::wstring> opens;
    for (const Row& row : rig.Finish()) {
      if (row.event.kind == EventKind::kRegOpenKey) {
        opens.push_back(row.path);
      }
    }
    // The blocks' names are the kernel session's, the pairs both sessions'.
    const std::wstring named = std::wstring(kName) + L"\\Sub";
    EXPECT_EQ(opens, (Texts{L"Sub", L"Sub", channel == Channel::kKernel ? L"Sub" : named}));
  }
}

// The object's close can be among the lost: what an operation before the gap or in the window after
// it told is another key's.
TEST_F(MergeKeyBlocksTest, NoOperationFromBeforeAGapsWindowEndsTellsAKeysName) {
  const std::int64_t gap = kT + kSecond;
  rig_.Add(Created(1, kBlock, kName));
  rig_.AddAll(On(kBlock, {Open(kT, L"Sub")}));
  rig_.merger().Advance(gap);  // The operation counts, and its row is held.
  rig_.Add(RegistryOp(Operation::kRegQueryKey, gap, {.object = kBelow}), 1);
  rig_.AddAll(On(kBlock, {Open(gap + kWindow - 1, L"Sub")}));
  rig_.Add(Query(gap + kWindow + kApart));
  EXPECT_EQ(rig_.Finish().back().path, L"");
}

TEST_F(MergeKeyBlocksTest, RecordsMissingWithoutAMarkerEndWhatWasKnown) {
  rig_.Add(Created(1, kBlock, kName));
  rig_.AddAll(On(kBlock, {Open(kT, L"Sub")}));
  rig_.merger().MissingUpTo(Channel::kKernel, kT + 1);
  rig_.Add(Created(kT + 1, kOtherBlock, kOther));
  rig_.AddAll(On(kOtherBlock, {Open(kT + kApart, L"Sub", {.object = kBelow, .base = kBelow + 1})}));
  EXPECT_EQ(Paths(), (Texts{L"Sub", std::wstring(kOther) + L"\\Sub"}));
}

TEST_F(MergeKeyBlocksTest, TheRundownNamesTheRowsFromBeforeItUnlessARecordIsMissing) {
  for (const std::wstring_view missing : {L"", L"mock"}) {
    detail::MergeOptions options = Microseconds();
    options.await_open_keys = true;
    MergeRig rig(options);
    rig.AddAll(On(kBlock, {Open(kT, L"Sub")}));
    rig.merger().SetKeyBlocks({.names = {{.block = kBlock, .time = kT + kApart, .name = kName}}});
    rig.merger().SetOpenKeys({.time = kT + (2 * kApart), .end = kT + (2 * kApart), .keys = {}});
    rig.merger().SettleOpenKeys(missing);
    EXPECT_EQ(rig.Finish().back().path, missing.empty() ? std::wstring(kName) + L"\\Sub" : L"Sub");
    EXPECT_EQ(rig.merger().key_block_counts().rundown, missing.empty() ? 1U : 0U);
  }
}

TEST_F(MergeKeyBlocksTest, TheKernelSessionsRecordsAreNotHeld) {
  rig_.Add(Created(1, kBlock, kName));
  rig_.Add(KernelOf(Query(kT), kBlock));
  EXPECT_EQ(rig_.merger().Counters().held, 0U);
  EXPECT_EQ(rig_.merger().Counters().records, 2U);
  EXPECT_GT(rig_.merger().RetainedBytes().names, 0U);
}

TEST(KeyBlocksTest, PastTheBoundOfObjectsEverythingStartsOver) {
  detail::ReorderWindow window;
  detail::KeyBlocks blocks({.frequency = kSecond, .window = kWindow, .most_objects = 1});
  constexpr std::size_t kBytes = 4096;
  RecordChannel channel({.records = 4, .bytes = kBytes, .max_record_bytes = kBytes / 2});
  for (const std::uint64_t object : {kKeyObject, kBelow}) {
    EXPECT_EQ(blocks.dropped(), 0U);
    test::Push(channel, Open(kT, kName, {.object = object, .base = 0}));
    static_cast<void>(channel.TryPop([&](const RawRecord& record, const PartReader& parts) {
      blocks.Arrived(Channel::kManifest, window.At(window.Add(Channel::kManifest, record, parts)));
    }));
  }
  EXPECT_EQ(blocks.dropped(), 1U);
}

TEST(KeyBlocksTest, AnObjectOfWhichNothingIsKnownDoesNotStay) {
  constexpr std::size_t kBytes = 4096;
  detail::ReorderWindow window;
  detail::ContainerProcesses containers;
  detail::KeyBlocks blocks({.frequency = kSecond, .window = kWindow, .most_objects = 1});
  RecordChannel channel({.records = 4, .bytes = kBytes, .max_record_bytes = kBytes / 2});
  std::int64_t time = kT;
  for (const std::uint64_t object : {kKeyObject, kBelow}) {
    for (const Rec& rec : {Close(time, object), Query(time + kApart, object)}) {
      test::Push(channel, rec);
      static_cast<void>(channel.TryPop([&](const RawRecord& record, const PartReader& parts) {
        detail::HeldRecord& held = window.At(window.Add(Channel::kManifest, record, parts));
        blocks.Arrived(Channel::kManifest, held);
        blocks.Taken(held, containers);
      }));
    }
    time += kSecond;
  }
  EXPECT_EQ(blocks.dropped(), 0U);
}

}  // namespace
}  // namespace qi::capture
