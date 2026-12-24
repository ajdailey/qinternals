// The merge's bounded tables: HashIndex, NameTable and the ProcessTracker's limits.

#include "name_table.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <unordered_map>

#include "process_tracker.h"
#include "qi/capture/hash_index.h"

namespace qi::capture::detail {
namespace {

constexpr std::size_t kAmpleBytes = std::size_t{1} << 20;

constexpr std::int64_t kJoinWindow = 2000;
constexpr std::uint64_t kMiB = std::uint64_t{1} << 20;
constexpr std::uint32_t kModuleBytes = 0x1000;

[[nodiscard]] Name Text(std::wstring text) {
  return std::make_shared<const std::wstring>(std::move(text));
}

TEST(HashIndexTest, SetsAndErasesAgreeWithAMap) {
  constexpr std::uint32_t kChanges = 200'000;
  constexpr std::uint64_t kKeys = 5000;
  const std::uint32_t seed = std::random_device()();
  SCOPED_TRACE(seed);
  std::mt19937_64 random(seed);
  std::unordered_map<std::uint64_t, std::uint32_t> expected;
  HashIndex<std::uint64_t> index;
  for (std::uint32_t i = 0; i < kChanges; ++i) {
    const std::uint64_t key = random() % kKeys;
    if (random() % 3 == 0) {
      index.Erase(key);
      expected.erase(key);
    } else {
      index.Set(key, i);
      expected[key] = i;
    }
  }
  EXPECT_EQ(index.size(), expected.size());
  for (std::uint64_t key = 0; key < kKeys; ++key) {
    const auto found = expected.find(key);
    EXPECT_EQ(index.Find(key),
              found != expected.end() ? std::optional(found->second) : std::nullopt)
        << key;
  }
}

// Keys that share a slot in an index without a secret, as the writer of a capture file can choose
// them: here they spread, so that a lookup looks at few slots.
TEST(HashIndexTest, KeysChosenForOneSlotSpread) {
  constexpr std::uint32_t kKeys = 512;
  constexpr std::uint64_t kSlots = 1024;
  constexpr std::size_t kMostProbes = 8;  // For a key, on average; chance gives under 2.
  HashIndex<std::uint64_t> index;
  std::vector<std::uint64_t> keys;
  for (std::uint64_t key = 0; keys.size() < kKeys; ++key) {
    if (MixBits(key) % kSlots == 0) {
      index.Set(key, static_cast<std::uint32_t>(keys.size()));
      keys.push_back(key);
    }
  }
  ASSERT_EQ(index.capacity(), kSlots);
  std::size_t probes = 0;
  for (const std::uint64_t key : keys) {
    probes += index.ProbesOf(key);
  }
  EXPECT_LE(probes, kKeys * kMostProbes);
}

TEST(NameTableTest, PastItsEntriesTheOneUnusedLongestGoes) {
  NameTable table({.entries = 3, .bytes = kAmpleBytes});
  for (std::uint64_t address = 1; address <= 3; ++address) {
    table.Set(address, Text(L"n"), 0);
  }
  EXPECT_NE(table.Find(1).name, nullptr);
  table.Set(4, Text(L"n"), 0);
  EXPECT_EQ(table.Find(2).name, nullptr);
  EXPECT_NE(table.Find(1).name, nullptr);
  EXPECT_NE(table.Find(3).name, nullptr);
  EXPECT_EQ(table.size(), 3U);
  EXPECT_EQ(table.evicted(), 1U);
}

TEST(NameTableTest, PastItsTextTheOldestGo) {
  constexpr std::size_t kThreeTexts = 100 * sizeof(wchar_t);
  constexpr std::size_t kLength = 30;
  constexpr std::uint64_t kNames = 10;
  NameTable table({.bytes = kThreeTexts});
  for (std::uint64_t address = 1; address <= kNames; ++address) {
    table.Set(address, Text(std::wstring(kLength, L'a')), 0);
  }
  EXPECT_EQ(table.size(), 3U);
  EXPECT_EQ(table.evicted(), 7U);
  // Replacing and erasing give their text back.
  table.Set(kNames, Text(L"b"), 1);
  table.Erase(kNames - 1, 1);
  table.Set(kNames + 1, Text(std::wstring(2 * kLength, L'a')), 1);
  EXPECT_EQ(table.evicted(), 7U);
  EXPECT_EQ(table.size(), 3U);
}

TEST(NameTableTest, AnOlderRecordNeitherReplacesNorErasesANewerName) {
  constexpr std::int64_t kNew = 100;
  NameTable table({.bytes = kAmpleBytes});
  table.Set(1, Text(L"new"), kNew);
  table.Set(1, Text(L"old"), kNew - 1);
  table.Erase(1, kNew - 1);
  ASSERT_NE(table.Find(1).name, nullptr);
  EXPECT_EQ(*table.Find(1).name, L"new");
  EXPECT_EQ(table.Find(1).time, kNew);
  table.Erase(1, kNew);
  EXPECT_EQ(table.Find(1).name, nullptr);
}

TEST(ProcessTrackerTest, PastItsInstancesTheOneEndedFirstGoes) {
  constexpr std::int64_t kLast = 40;
  ProcessTracker tracker({.instances = 3}, kJoinWindow, {});
  static_cast<void>(tracker.Started({.pid = 1, .create_time = 1}, 0, L"one", 1));
  static_cast<void>(tracker.Started({.pid = 2, .create_time = 2}, 0, L"two", 2));
  static_cast<void>(tracker.Started({.pid = 3, .create_time = 3}, 0, L"three", 3));
  tracker.Exited(2, 4);
  static_cast<void>(tracker.Started({.pid = 4, .create_time = 4}, 0, L"four", kLast - 1));
  EXPECT_EQ(tracker.size(), 3U);
  EXPECT_EQ(tracker.evicted(), 1U);
  EXPECT_EQ(tracker.At(1, kLast).info.image, L"one");
  EXPECT_EQ(tracker.At(3, kLast).info.image, L"three");
}

TEST(ProcessTrackerTest, PastItsModulesALoadIsCountedAndDropped) {
  ProcessTracker tracker({.modules = 2}, kJoinWindow, {});
  ProcessInstance& process = tracker.At(1, 0);
  for (std::uint64_t i = 1; i <= 3; ++i) {
    tracker.Loaded(process, i * kMiB, kModuleBytes, L"m");
  }
  EXPECT_NE(tracker.ModuleAt(process, 2 * kMiB), nullptr);
  EXPECT_EQ(tracker.ModuleAt(process, 3 * kMiB), nullptr);
  EXPECT_EQ(tracker.modules_refused(), 1U);
  tracker.Unloaded(process, kMiB);
  tracker.Loaded(process, 3 * kMiB, kModuleBytes, L"m");
  EXPECT_NE(tracker.ModuleAt(process, 3 * kMiB), nullptr);
}

// An image over two earlier ones: neither is there any more.
TEST(ModuleListTest, AnOverlappingLoadReplacesWhatItCovers) {
  ModuleList list;
  EXPECT_EQ(list.Load(1, 0x1000, 0x1000, L"a"), 1);
  EXPECT_EQ(list.Load(2, 0x3000, 0x1000, L"b"), 1);
  EXPECT_EQ(list.Load(3, 0x8000, 0x1000, L"c"), 1);
  EXPECT_EQ(list.Load(4, 0x1800, 0x2000, L"d"), -1);
  EXPECT_EQ(list.Find(0x1000), nullptr);
  ASSERT_NE(list.Find(0x37FF), nullptr);
  EXPECT_EQ(list.Find(0x37FF)->path, L"d");
  EXPECT_EQ(list.Find(0x3800), nullptr);
  EXPECT_EQ(list.size(), 2U);
}

TEST(ModuleListTest, AnImageIsThereByItsBaseAndItsSize) {
  constexpr std::uint64_t kBase = 0x10000;
  ModuleList list;
  EXPECT_EQ(list.Load(1, kBase, kModuleBytes, L"a"), 1);
  EXPECT_TRUE(list.Has(kBase, kModuleBytes));
  EXPECT_FALSE(list.Has(kBase, kModuleBytes / 2));
  EXPECT_FALSE(list.Has(kBase + 1, kModuleBytes));
}

TEST(ModuleListTest, AnUnloadedImageIsNotFound) {
  constexpr std::uint64_t kBase = 0x10000;
  ModuleList list;
  EXPECT_EQ(list.version(), 0U);
  EXPECT_EQ(list.Load(1, kBase, kModuleBytes, L"a"), 1);
  EXPECT_EQ(list.version(), 1U);
  EXPECT_TRUE(list.Unload({.id = 2, .base = kBase}));
  EXPECT_EQ(list.version(), 2U);
  EXPECT_EQ(list.Find(kBase), nullptr);
  EXPECT_FALSE(list.Unload({.id = 3, .base = kBase}));
  EXPECT_EQ(list.version(), 2U) << "nothing changed";
}

}  // namespace
}  // namespace qi::capture::detail
