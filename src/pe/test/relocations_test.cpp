// ParseRelocations over made-up base relocation blocks, and DynamicRelocationsOffset and
// FunctionOverrideRelocations over made-up load configurations and tables: the places an override
// names, PE32 and PE32+, other symbols skipped, and every size that runs past its container
// refused.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

#include "pe_builder.h"
#include "qi/common/expected.h"
#include "qi/pe/pe_image.h"
#include "qi/test_support/result_value.h"

namespace qi::pe {
namespace {

using testing::BuildOverrideTable;
using testing::Bytes;
using testing::Put;

constexpr std::uint32_t kPage = 0x1000;
constexpr std::uint16_t kRel32At40 = 0x1040;
constexpr std::uint16_t kBranch26At80 = 0x2080;
constexpr std::uint16_t kThunkAtC0 = 0x30C0;
constexpr std::size_t kSymbolAt = 8;  // The first entry's Symbol, after the table header.

// HIGHLOW and DIR64 entries of two blocks, ABSOLUTE padding left out, another type without a
// width; a block that runs past the directory fails.
TEST(BaseRelocationsTest, ReadsEachBlock) {
  constexpr std::size_t kHeader = 8;
  constexpr std::uint32_t kFirstPage = 0x1000;
  constexpr std::uint32_t kSecondPage = 0x2000;
  constexpr std::uint16_t kDir64At10 = 0xA010;
  constexpr std::uint16_t kHighLowAt20 = 0x3020;
  constexpr std::uint16_t kDir64At8 = 0xA008;
  constexpr std::uint16_t kAbsolute = 0x0000;
  constexpr std::uint16_t kUnknownType = 0x5010;
  const auto block = [](std::uint32_t page, std::vector<std::uint16_t> entries) {
    std::vector<std::byte> bytes(kHeader + (entries.size() * sizeof(std::uint16_t)));
    const auto size = static_cast<std::uint32_t>(bytes.size());
    std::memcpy(bytes.data(), &page, sizeof(page));
    std::memcpy(std::span(bytes).subspan(sizeof(page)).data(), &size, sizeof(size));
    std::memcpy(std::span(bytes).subspan(kHeader).data(), entries.data(),
                entries.size() * sizeof(std::uint16_t));
    return bytes;
  };
  std::vector<std::byte> directory = block(kFirstPage, {kDir64At10, kHighLowAt20});
  const std::vector<std::byte> second = block(kSecondPage, {kDir64At8, kAbsolute});
  directory.insert(directory.end(), second.begin(), second.end());
  EXPECT_EQ(test_support::ValueOf(ParseRelocations(directory)),
            (std::vector<Relocation>{{.rva = kFirstPage + 0x10, .width = sizeof(std::uint64_t)},
                                     {.rva = kFirstPage + 0x20, .width = sizeof(std::uint32_t)},
                                     {.rva = kSecondPage + 0x8, .width = sizeof(std::uint64_t)}}));
  std::vector<std::byte> past = block(kFirstPage, {kDir64At10});
  constexpr std::byte kPastTheDirectory{0x40};
  past.at(sizeof(std::uint32_t)) = kPastTheDirectory;  // The block's size.
  EXPECT_FALSE(ParseRelocations(past));
  EXPECT_EQ(test_support::ValueOf(ParseRelocations(block(kFirstPage, {kUnknownType}))),
            (std::vector<Relocation>{{.rva = kFirstPage + 0x10, .width = 0}}))
      << "another type: its bytes cannot be predicted";
  const Result<std::vector<Relocation>> none = ParseRelocations({});
  ASSERT_TRUE(none);
  EXPECT_TRUE(none->empty());
}

TEST(DynamicRelocationsTest, AnOverrideNamesItsPlaces) {
  const std::vector<Relocation> expected{{.rva = kPage + 0x40, .width = 4},
                                         {.rva = kPage + 0x80, .width = 4},
                                         {.rva = kPage + 0xC0, .width = 0}};
  EXPECT_EQ(test_support::ValueOf(FunctionOverrideRelocations(
                BuildOverrideTable(kPage, {kRel32At40, kBranch26At80, kThunkAtC0}), true)),
            expected);
  EXPECT_EQ(
      test_support::ValueOf(FunctionOverrideRelocations(
          BuildOverrideTable(kPage, {kRel32At40, kBranch26At80, kThunkAtC0}, sizeof(std::uint32_t)),
          false)),
      expected)
      << "PE32: a 4-byte symbol";
  Bytes other = BuildOverrideTable(kPage, {kRel32At40});
  Put(other, kSymbolAt, std::uint64_t{3});  // GUARD_IMPORT_CONTROL_TRANSFER
  EXPECT_EQ(test_support::ValueOf(FunctionOverrideRelocations(other, true)),
            std::vector<Relocation>{})
      << "another symbol";
}

TEST(DynamicRelocationsTest, EverySizePastItsContainerIsRefused) {
  const Bytes table = BuildOverrideTable(kPage, {kRel32At40});
  // Table Size, entry BaseRelocSize, FuncOverrideSize, RvaSize, BaseRelocSize, block size.
  constexpr std::uint32_t kHuge = 0x7FFFFFFF;
  for (const std::size_t field : {std::size_t{4}, std::size_t{16}, std::size_t{20}, std::size_t{32},
                                  std::size_t{36}, std::size_t{48}}) {
    Bytes broken = table;
    Put(broken, field, kHuge);
    const Result<std::vector<Relocation>> parsed = FunctionOverrideRelocations(broken, true);
    ASSERT_FALSE(parsed) << "field at " << field;
    EXPECT_EQ(parsed.error().code(), kErrorBadExeFormat);
  }
  Bytes version_two = table;
  Put(version_two, 0, std::uint32_t{2});
  EXPECT_FALSE(FunctionOverrideRelocations(version_two, true)) << "version 2";
  EXPECT_FALSE(FunctionOverrideRelocations({}, true));
}

TEST(DynamicRelocationsTest, TheLoadConfigurationNamesTheTableBySection) {
  constexpr std::size_t kOffsetField = 0xE0;
  constexpr std::uint32_t kConfigSize = 0x100;
  constexpr std::uint32_t kRawSize = 0x200;
  constexpr std::uint32_t kInSection = 0x10;
  ImageHeaders headers;
  headers.pe32_plus = true;
  headers.sections = {{.raw_offset = kRawSize, .raw_size = kRawSize},
                      {.raw_offset = 2 * kRawSize, .raw_size = kRawSize}};
  Bytes config;
  Put(config, 0, kConfigSize);
  Put(config, kOffsetField, kInSection);
  Put(config, kOffsetField + 4, std::uint16_t{2});
  config.resize(kConfigSize);
  EXPECT_EQ(DynamicRelocationsOffset(headers, config),
            std::optional<std::uint64_t>((2 * kRawSize) + kInSection));
  Bytes outside = config;
  Put(outside, kOffsetField, kRawSize);
  EXPECT_EQ(DynamicRelocationsOffset(headers, outside), std::nullopt) << "past the section";
  Bytes no_section = config;
  Put(no_section, kOffsetField + 4, std::uint16_t{3});
  EXPECT_EQ(DynamicRelocationsOffset(headers, no_section), std::nullopt);
  Bytes section_zero = config;
  Put(section_zero, kOffsetField + 4, std::uint16_t{0});
  EXPECT_EQ(DynamicRelocationsOffset(headers, section_zero), std::nullopt)
      << "sections count from 1";
  Bytes short_config = config;
  Put(short_config, 0, std::uint32_t{kOffsetField});
  EXPECT_EQ(DynamicRelocationsOffset(headers, short_config), std::nullopt)
      << "a configuration that ends before the fields";
  headers.pe32_plus = false;
  constexpr std::size_t kOffsetField32 = 0x88;
  Bytes config32;
  Put(config32, 0, kConfigSize);
  Put(config32, kOffsetField32, kInSection);
  Put(config32, kOffsetField32 + 4, std::uint16_t{1});
  config32.resize(kConfigSize);
  EXPECT_EQ(DynamicRelocationsOffset(headers, config32),
            std::optional<std::uint64_t>(kRawSize + kInSection));
}

}  // namespace
}  // namespace qi::pe
