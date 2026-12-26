// What the merge's structures retain, and that a burst's memory is given back.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>

#include "lru_slots.h"
#include "merge_rig.h"
#include "process_tracker.h"
#include "qi/capture/hash_index.h"
#include "qi/capture/merge_counters.h"
#include "qi/capture/record_channel.h"
#include "reorder_window.h"
#include "slot_pool.h"

namespace qi::capture::detail {
namespace {

using test::FileCreate;
using test::kObject;
using test::kT;
using test::kWindow;
using test::Make;
using test::MergeRig;
using test::Rec;

using Pool = SlotPool<std::uint64_t>;

TEST(SlotPoolTest, ASlotIsFreshAndNoTwoInUseAreOne) {
  constexpr std::size_t kSlots = 3 * Pool::kBlock;
  Pool pool;
  std::set<std::uint32_t> used;
  for (std::size_t i = 0; i < kSlots; ++i) {
    const std::uint32_t slot = pool.Acquire();
    EXPECT_TRUE(used.insert(slot).second);
    EXPECT_EQ(pool.At(slot), 0U);
    pool.At(slot) = i + 1;
  }
  const std::uint32_t again = *used.rbegin();
  pool.Release(again);
  EXPECT_EQ(pool.Acquire(), again);
  EXPECT_EQ(pool.At(again), 0U);
  EXPECT_EQ(pool.blocks(), 3U);
}

TEST(SlotPoolTest, EmptyBlocksPastTheSparesAreFreedAndUsedAgain) {
  constexpr std::size_t kBlocks = 3 * Pool::kSpareBlocks;
  Pool pool;
  for (int round = 0; round < 2; ++round) {
    std::set<std::uint32_t> used;
    for (std::size_t i = 0; i < kBlocks * Pool::kBlock; ++i) {
      used.insert(pool.Acquire());
    }
    EXPECT_EQ(used.size(), kBlocks * Pool::kBlock);
    EXPECT_EQ(pool.blocks(), kBlocks);
    for (const std::uint32_t slot : used) {
      pool.Release(slot);
    }
    EXPECT_EQ(pool.blocks(), Pool::kSpareBlocks);
  }
}

TEST(LruSlotsTest, TheOldestIsTheOneUnusedLongest) {
  LruSlots slots;
  EXPECT_EQ(slots.oldest(), LruSlots::kNone);
  const std::uint32_t a = slots.Acquire();
  const std::uint32_t b = slots.Acquire();
  const std::uint32_t c = slots.Acquire();
  slots.Touch(a);
  EXPECT_EQ(slots.oldest(), b);
  slots.Release(b);
  EXPECT_EQ(slots.oldest(), c);
  EXPECT_EQ(slots.Acquire(), b);
  slots.Release(c);
  slots.Release(a);
  EXPECT_EQ(slots.oldest(), b);
}

TEST(HashIndexTest, ErasedEntriesGiveTheirSlotsBack) {
  constexpr std::uint32_t kEntries = 100'000;
  constexpr std::uint32_t kKept = 10;
  HashIndex<std::uint64_t> index;
  for (std::uint32_t i = 0; i < kEntries; ++i) {
    index.Set(i, i);
  }
  const std::size_t full = index.RetainedBytes();
  for (std::uint32_t i = kKept; i < kEntries; ++i) {
    index.Erase(i);
  }
  EXPECT_LT(index.RetainedBytes(), full / 100);
  for (std::uint32_t i = 0; i < kKept; ++i) {
    EXPECT_EQ(index.Find(i), std::optional(i));
  }
}

// Steady traffic keeps the window from ever emptying after a burst.
TEST(MergeMemoryTest, TheWindowGivesABurstsSlotsBackWhileItHoldsRecords) {
  constexpr std::int64_t kBurst = 200'000;
  constexpr std::int64_t kSteady = 100;
  MergeRig rig;
  const auto add = [&rig](std::int64_t time) {
    rig.Add(FileCreate(time, L"\\Device\\Mock\\a.txt", {.irp = static_cast<std::uint64_t>(time)}));
  };
  for (std::int64_t i = 0; i < kBurst; ++i) {
    add(kT + (i / kSteady));
  }
  const std::size_t burst = rig.merger().RetainedBytes().window;
  EXPECT_GT(burst, kBurst * sizeof(HeldRecord));
  const std::int64_t after = kT + kBurst;
  for (std::int64_t i = 0; i < kSteady; ++i) {
    add(after + i);
  }
  static_cast<void>(rig.merger().Advance(after + kWindow - 1));
  EXPECT_EQ(rig.merger().Counters().held, static_cast<std::size_t>(kSteady));
  constexpr std::size_t kSlots =
      (SlotPool<HeldRecord>::kSpareBlocks + 2) * SlotPool<HeldRecord>::kBlock;
  EXPECT_LT(rig.merger().RetainedBytes().window, 2 * kSlots * sizeof(HeldRecord));
  EXPECT_LT(rig.merger().RetainedBytes().window, burst / 4);
}

// A joined path counts in the window's bytes until its record goes.
TEST(MergeMemoryTest, AJoinedPathCountsInTheWindowsBytes) {
  constexpr std::size_t kLength = 1000;
  MergeRig rig;
  Rec path = test::FileOp(Operation::kFileRenamePath, kT);
  path.detail = std::wstring(kLength, L'p');
  rig.AddAll({path, test::FileOp(Operation::kFileRename, kT + kWindow)});
  static_cast<void>(rig.merger().Advance(kT + kWindow));
  EXPECT_EQ(rig.merger().Counters().held, 1U);
  EXPECT_EQ(rig.merger().Counters().held_bytes, kLength * sizeof(wchar_t));
  static_cast<void>(rig.Finish());
  EXPECT_EQ(rig.merger().Counters().held_bytes, 0U);
}

TEST(MergeMemoryTest, EachPartCountsWhatItHolds) {
  constexpr std::size_t kLength = 1000;
  constexpr std::size_t kText = kLength * sizeof(wchar_t);
  constexpr std::uint64_t kModuleBytes = 0x1000;
  const std::wstring text(kLength, L'a');
  MergeRig rig;
  const MergeBytes before = rig.merger().RetainedBytes();
  rig.AddAll({FileCreate(kT, text), test::FileEnd(kT + 1)});
  EXPECT_GE(rig.merger().RetainedBytes().window, before.window + kText);
  Rec image = Make(Operation::kImageLoad, Source::kProcess, kT + 2);
  image.record.key = test::kUserAddress;
  image.record.value = kModuleBytes;
  image.name = text;
  Rec filter = Make(Operation::kFilterOperation, Source::kKernelFile, kT + 3);
  rig.AddAll(
      {image, filter, test::ProcessStart(kT + 4, {.pid = test::kPid + 4, .create_time = 1}, text)});
  static_cast<void>(rig.Finish());
  const MergeBytes after = rig.merger().RetainedBytes();
  EXPECT_GE(after.names, before.names + kText);
  EXPECT_GE(after.processes, before.processes + (2 * kText)) << "a module and an image";
  EXPECT_GT(after.filter_passes, before.filter_passes);
  EXPECT_EQ(after.Total(), after.window + after.names + after.processes + after.filter_passes);

  constexpr ChannelLimits kLimits{.records = 8, .bytes = 4096, .max_record_bytes = 1024};
  EXPECT_EQ(RecordChannel(kLimits).RetainedBytes(),
            (kLimits.records * sizeof(RawRecord)) + kLimits.bytes);
}

TEST(ProcessTrackerTest, PastItsTextTheInstanceEndedFirstGoes) {
  constexpr std::size_t kLength = 100;
  constexpr std::size_t kText = kLength * sizeof(wchar_t);
  ProcessTracker tracker({.text_bytes = 3 * kText}, 1, {});
  const std::wstring text(kLength, L'a');
  static_cast<void>(tracker.Started({.pid = 1, .create_time = 1}, 0, text, 1));
  static_cast<void>(tracker.Started({.pid = 2, .create_time = 2}, 0, text, 2));
  tracker.Exited(2, 3);
  ProcessInstance& third = tracker.Started({.pid = 3, .create_time = 3}, 0, text, 4);
  EXPECT_EQ(tracker.evicted(), 0U);
  tracker.SetCommandLine(third, {.text = text});
  EXPECT_EQ(tracker.evicted(), 1U);
  EXPECT_EQ(tracker.size(), 2U);
  EXPECT_EQ(tracker.At(1, 10).info.image, text);
  EXPECT_EQ(tracker.At(3, 10).info.command_line, text);
  // What went gives its text back.
  static_cast<void>(tracker.Started({.pid = 4, .create_time = 4}, 0, L"", 4));
  EXPECT_EQ(tracker.evicted(), 1U);
}

TEST(ProcessTrackerTest, PastItsModulesTextALoadIsRefusedUntilOneGoes) {
  constexpr std::size_t kLength = 100;
  constexpr std::uint64_t kBase = 0x100000;
  constexpr std::uint64_t kBytes = 0x1000;
  const std::wstring text(kLength, L'a');
  ProcessTracker tracker({.module_text_bytes = 2 * kLength * sizeof(wchar_t)}, 1, {});
  ProcessInstance& process = tracker.At(1, 0);
  for (std::uint64_t i = 1; i <= 3; ++i) {
    tracker.Loaded(process, i * kBase, kBytes, text);
  }
  EXPECT_EQ(tracker.modules_refused(), 1U);
  EXPECT_EQ(tracker.ModuleAt(process, 3 * kBase), nullptr);
  tracker.Unloaded(process, kBase);
  tracker.Loaded(process, 3 * kBase, kBytes, text);
  EXPECT_NE(tracker.ModuleAt(process, 3 * kBase), nullptr);
}

}  // namespace
}  // namespace qi::capture::detail
