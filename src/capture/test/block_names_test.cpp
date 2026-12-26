// The names of the key control blocks over time.

#include "block_names.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace qi::capture::detail {
namespace {

constexpr std::uint64_t kBlock = 0xFFFF'C000'0000'1000;
constexpr std::int64_t kSlack = 5;
constexpr std::int64_t kT = 1000;
constexpr std::int64_t kStep = 10;
constexpr std::int64_t kFar = kT + 100;
constexpr std::uint64_t kLost = 0xFFFF'C000'0000'2000;
constexpr const wchar_t* kOne = L"\\REGISTRY\\MACHINE\\ONE";
constexpr const wchar_t* kTwo = L"\\REGISTRY\\MACHINE\\TWO";

[[nodiscard]] std::wstring NameAt(const BlockNames& names, std::int64_t time,
                                  std::uint64_t block = kBlock) {
  const std::optional<BlockNames::Life> life = names.At({.block = block, .time = time});
  return life && life->name ? *life->name : L"";
}
[[nodiscard]] std::int64_t CreatedAt(const BlockNames& names, std::int64_t time) {
  const std::optional<BlockNames::Life> life = names.At({.block = kBlock, .time = time});
  return life ? life->created : 0;
}

TEST(BlockNamesTest, AReusedBlockHasEachNameInItsTime) {
  BlockNames names({}, kSlack, false);
  names.Created({.block = kBlock, .time = kT + (2 * kStep)}, kTwo);
  names.Created({.block = kBlock, .time = kT}, kOne);
  names.Deleted({.block = kBlock, .time = kT + kStep});
  EXPECT_EQ(NameAt(names, kT - 1), L"");
  EXPECT_EQ(NameAt(names, kT), kOne);
  EXPECT_EQ(NameAt(names, kT + kStep + kSlack), kOne)
      << "the close's own event can follow the delete";
  EXPECT_EQ(NameAt(names, kT + kStep + kSlack + 1), L"");
  EXPECT_EQ(NameAt(names, kT + (2 * kStep)), kTwo);
  EXPECT_EQ(CreatedAt(names, kT + (2 * kStep)), kT + (2 * kStep));
}

// A create without a whole name still ends the key before it.
TEST(BlockNamesTest, ACreateWithoutAWholeNameEndsTheOldOne) {
  BlockNames names({}, kSlack, false);
  names.Created({.block = kBlock, .time = kT}, kOne);
  names.Created({.block = kBlock, .time = kT + 1}, L"ONE");
  EXPECT_EQ(NameAt(names, kT + 1), L"");
}

TEST(BlockNamesTest, TheRundownNamesABlockFromBeforeUnlessAnEventDoes) {
  BlockNames names({}, kSlack, true);
  names.Created({.block = kBlock, .time = kT - 1}, kTwo);           // Another key was there before.
  names.Created({.block = kBlock + 1, .time = kT + kSlack}, kTwo);  // Reused after the rundown.
  names.Deleted({.block = kBlock + 2, .time = kT + kSlack});        // Gone after it.
  names.Deleted({.block = kBlock + 3, .time = kT - kSlack});
  names.Deleted({.block = kLost, .time = kT - kSlack});  // The create after it is not known.
  names.Created({.block = kBlock + 3, .time = kT - 4}, kTwo);
  EXPECT_EQ(names.SetRundown({{.block = kBlock, .time = kT, .name = kOne},
                              {.block = kBlock + 1, .time = kT, .name = kOne},
                              {.block = kBlock + 2, .time = kT, .name = kOne},
                              {.block = kBlock + 3, .time = kT, .name = kOne},
                              {.block = kBlock + 4, .time = kT, .name = L"ONE"},
                              {.block = kLost, .time = kT, .name = kOne}}),
            2U);
  EXPECT_EQ(NameAt(names, 1), L"");
  EXPECT_EQ(NameAt(names, kT), kTwo);
  EXPECT_EQ(NameAt(names, 1, kBlock + 1), kOne);
  EXPECT_EQ(NameAt(names, kT + kSlack, kBlock + 1), kTwo);
  EXPECT_EQ(NameAt(names, 1, kBlock + 2), kOne);
  EXPECT_EQ(NameAt(names, kFar, kBlock + 2), L"");
  EXPECT_EQ(NameAt(names, 1, kBlock + 3), L"") << "an earlier key's time";
  EXPECT_EQ(NameAt(names, kT, kBlock + 4), L"");
  EXPECT_EQ(NameAt(names, 1, kLost), L"");
  EXPECT_EQ(names.SetRundown({{.block = kLost + 1, .time = kT, .name = kOne}}), 0U) << "once";
}

TEST(BlockNamesTest, ARestartDropsEveryNameFromBeforeIt) {
  BlockNames names({}, kSlack, true);
  names.Created({.block = kBlock, .time = kT}, kOne);
  names.Restart(kT + kStep);
  names.Created({.block = kBlock + 1, .time = kT + kStep - 1}, kOne);
  names.Created({.block = kBlock + 2, .time = kT + kStep}, kOne);
  EXPECT_EQ(NameAt(names, kT + (2 * kStep)), L"");
  EXPECT_EQ(NameAt(names, kT + (2 * kStep), kBlock + 1), L"");
  EXPECT_EQ(NameAt(names, kT + (2 * kStep), kBlock + 2), kOne);
  EXPECT_EQ(names.SetRundown({{.block = kBlock, .time = kT, .name = kOne}}), 0U);
}

TEST(BlockNamesTest, PruneFreesDeletedBlocksOnceTheRundownIsSet) {
  BlockNames names({}, kSlack, true);
  names.Created({.block = kBlock, .time = kT}, kOne);
  names.Deleted({.block = kBlock, .time = kT + 1});
  names.Prune(kFar);
  EXPECT_EQ(names.size(), 1U);
  static_cast<void>(names.SetRundown({}));
  names.Prune(kT + 1 + kSlack);
  EXPECT_EQ(NameAt(names, kT + 1 + kSlack), kOne);
  names.Prune(kT + 2 + kSlack);
  EXPECT_EQ(names.size(), 0U);
  names.Deleted({.block = kBlock, .time = kFar + kStep});
  EXPECT_EQ(names.size(), 0U) << "a block it did not know";
}

TEST(BlockNamesTest, PastALimitANameIsRefusedAndNoOldOneStays) {
  BlockNames blocks({.blocks = 1}, kSlack, false);
  blocks.Created({.block = kBlock, .time = kT}, kOne);
  blocks.Created({.block = kBlock + 1, .time = kT}, kOne);
  EXPECT_EQ(NameAt(blocks, kT, kBlock + 1), L"");
  EXPECT_EQ(blocks.refused(), 1U);
  const std::size_t room = std::wstring(kOne).size() * sizeof(wchar_t);
  BlockNames text({.blocks = 2, .bytes = room}, kSlack, false);
  text.Created({.block = kBlock, .time = kT}, kOne);
  text.Created({.block = kBlock, .time = kT + 1}, kTwo);
  EXPECT_EQ(NameAt(text, kT + 1), L"");
  EXPECT_EQ(text.refused(), 1U);
}

}  // namespace
}  // namespace qi::capture::detail
