#include "qi/native/string_table.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace qi::native {
namespace {

constexpr unsigned kLowByteMask = 0xFFU;
constexpr unsigned kBitsPerByte = 8U;
constexpr std::size_t kSlots = 16;  // Strings per RT_STRING block.
constexpr std::size_t kLastSlot = kSlots - 1;
constexpr std::size_t kUsageSlot = 3;
constexpr std::uint16_t kClaimedUnits = 10;

using Entries = std::array<std::wstring_view, kSlots>;

void AppendUnit(std::vector<std::byte>& bytes, std::uint16_t unit) {
  bytes.push_back(static_cast<std::byte>(unit & kLowByteMask));
  bytes.push_back(static_cast<std::byte>(unit >> kBitsPerByte));
}

// An RT_STRING block with entries[i] at index i; an empty view is an empty entry.
std::vector<std::byte> MakeBlock(const Entries& entries) {
  std::vector<std::byte> block;
  for (const std::wstring_view text : entries) {
    AppendUnit(block, static_cast<std::uint16_t>(text.size()));
    for (const wchar_t unit : text) {
      AppendUnit(block, static_cast<std::uint16_t>(unit));
    }
  }
  return block;
}

TEST(StringTableTest, ReadsAnEntryAfterEmptySlots) {
  Entries entries{};
  entries.at(kUsageSlot) = L"usage: qi";
  const std::vector<std::byte> block = MakeBlock(entries);
  EXPECT_EQ(ParseStringBlock(block, kUsageSlot), L"usage: qi");
  EXPECT_FALSE(ParseStringBlock(block, 0).has_value());
  EXPECT_FALSE(ParseStringBlock(block, kUsageSlot + 1).has_value());
}

TEST(StringTableTest, ReadsTheLastSlot) {
  Entries entries{};
  entries.at(0) = L"first";
  entries.at(kLastSlot) = L"last \x20AC";  // A code unit with a nonzero high byte.
  const std::vector<std::byte> block = MakeBlock(entries);
  EXPECT_EQ(ParseStringBlock(block, kLastSlot), L"last \x20AC");
  EXPECT_FALSE(ParseStringBlock(block, kSlots).has_value());
}

TEST(StringTableTest, LengthOverrunIsRejected) {
  std::vector<std::byte> block;
  AppendUnit(block, kClaimedUnits);  // Ten code units claimed, two present.
  AppendUnit(block, L'a');
  AppendUnit(block, L'b');
  EXPECT_FALSE(ParseStringBlock(block, 0).has_value());
  EXPECT_FALSE(ParseStringBlock(block, 1).has_value());
}

TEST(StringTableTest, BlockEndingBeforeTheIndexIsRejected) {
  std::vector<std::byte> block;
  AppendUnit(block, 1);
  AppendUnit(block, L'a');
  block.push_back(std::byte{0});  // Half a count.
  EXPECT_EQ(ParseStringBlock(block, 0), L"a");
  EXPECT_FALSE(ParseStringBlock(block, 1).has_value());
  EXPECT_FALSE(ParseStringBlock({}, 0).has_value());
}

// Ids in string_table_test.rc.
constexpr std::uint16_t kFirst = 1;
constexpr std::uint16_t kEmptySlot = 2;
constexpr std::uint16_t kThird = 3;
constexpr std::uint16_t kLastOfBlock = 15;
constexpr std::uint16_t kNoBlock = 20;
constexpr std::uint16_t kThirdBlock = 40;

TEST(StringTableTest, LoadsStringsFromTheExecutable) {
  EXPECT_EQ(LoadResourceString(kFirst), L"first");
  EXPECT_EQ(LoadResourceString(kThird), L"third");
  EXPECT_EQ(LoadResourceString(kLastOfBlock), L"last of block 1");
  EXPECT_EQ(LoadResourceString(kThirdBlock), L"in block 3");
}

TEST(StringTableTest, EmptySlotIsNameNotFound) {
  const Result<std::wstring> text = LoadResourceString(kEmptySlot);
  ASSERT_FALSE(text.has_value());
  EXPECT_EQ(text.error().kind(), ErrorKind::kWin32);
  EXPECT_EQ(text.error().code(), static_cast<std::uint32_t>(ERROR_RESOURCE_NAME_NOT_FOUND));
  EXPECT_EQ(text.error().operation(), L"string table entry 2");
}

TEST(StringTableTest, MissingBlockIsNameNotFound) {
  const Result<std::wstring> text = LoadResourceString(kNoBlock);
  ASSERT_FALSE(text.has_value());
  EXPECT_EQ(text.error().kind(), ErrorKind::kWin32);
  EXPECT_EQ(text.error().code(), static_cast<std::uint32_t>(ERROR_RESOURCE_NAME_NOT_FOUND));
  EXPECT_EQ(text.error().operation(), L"FindResourceExW(RT_STRING, 2)");
}

}  // namespace
}  // namespace qi::native
