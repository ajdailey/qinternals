// Registry keys named by their control blocks. One time unit is a microsecond.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "block_names.h"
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

TEST_F(MergeKeyBlocksTest, TwoCandidatesNameNothing) {
  rig_.Add(Created(1, kBlock, kName));
  const Rec open = Open(kT, L"Sub");
  rig_.AddAll({open, KernelOf(open, kBlock), KernelOf(open, kOtherBlock, 3)});
  EXPECT_EQ(Paths(), Texts{L"Sub"});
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
  for (const wchar_t* block_name : {kOther, kCopy}) {
    MergeRig rig(Microseconds());
    rig.Add(Created(1, kBlock, block_name));
    rig.Add(Open(kT, kName, {.object = kKeyObject, .base = 0}));
    rig.AddAll(On(kBlock, {Query(kT + kApart), Query(kT + (2 * kApart))}));
    const std::vector<Row> rows = rig.Finish();
    EXPECT_EQ(rows.at(0).path, kName) << "the name asked for";
    EXPECT_EQ(rows.at(1).path, block_name == kCopy ? kCopy : kName);
    EXPECT_EQ(rows.at(2).path, block_name == kCopy ? kCopy : kName);
  }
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

}  // namespace
}  // namespace qi::capture
