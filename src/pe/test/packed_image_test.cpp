// FindPackedSign: each rule, the order of the rules, and images that match none.

#include "qi/pe/packed_image.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "pe_builder.h"
#include "qi/pe/pe_image.h"

namespace qi::pe {
namespace {

constexpr std::uint32_t kCode = 0x60000020;  // Code, executable, readable.
constexpr std::uint32_t kData = 0xC0000040;  // Initialized data, readable, writable.
constexpr std::uint32_t kWritableCode = kCode | kData;
constexpr std::uint32_t kSize = 0x1000;
constexpr std::uint32_t kTextRva = 0x1000;
constexpr std::uint32_t kDataRva = 0x2000;

[[nodiscard]] Section MakeSection(std::string_view name, std::uint32_t rva,
                                  std::uint32_t characteristics) {
  Section section{.name = {},
                  .virtual_address = rva,
                  .virtual_size = kSize,
                  .raw_offset = rva,
                  .raw_size = kSize,
                  .characteristics = characteristics};
  std::memcpy(section.name.data(), name.data(), name.size());
  return section;
}

// Code the entry point is in, then data.
[[nodiscard]] ImageHeaders Plain() {
  ImageHeaders headers;
  headers.entry_point = kTextRva;
  headers.sections = {MakeSection(".text", kTextRva, kCode), MakeSection(".data", kDataRva, kData)};
  return headers;
}

TEST(PackedImageTest, AnOrdinaryImageMatchesNoRule) {
  EXPECT_EQ(FindPackedSign(Plain()), std::nullopt);
  EXPECT_EQ(FindPackedSign(ImageHeaders{}), std::nullopt);
  ImageHeaders no_entry = Plain();  // A DLL of resources and writable code.
  no_entry.entry_point = 0;
  no_entry.sections.front().virtual_address = 0;
  no_entry.sections.front().characteristics = kWritableCode;
  EXPECT_EQ(FindPackedSign(no_entry), std::nullopt);
}

TEST(PackedImageTest, TheEntryPointsSectionIsWritableAndExecutable) {
  ImageHeaders headers = Plain();
  headers.sections.back().characteristics = kWritableCode;
  EXPECT_EQ(FindPackedSign(headers), std::nullopt) << "not the entry point's section";
  headers.entry_point = kDataRva + kSize - 1;
  EXPECT_EQ(FindPackedSign(headers),
            (PackedMatch{.rule = PackedRule::kWritableEntryPoint, .section = 1}));
  headers.entry_point = kDataRva + kSize;
  EXPECT_EQ(FindPackedSign(headers), std::nullopt) << "past the section";
}

// Some linkers leave the virtual size 0; the loader then maps the file data.
TEST(PackedImageTest, ASectionWithoutAVirtualSizeHoldsItsFileData) {
  ImageHeaders headers = Plain();
  headers.sections.front().virtual_size = 0;
  headers.sections.front().characteristics = kWritableCode;
  EXPECT_EQ(FindPackedSign(headers),
            (PackedMatch{.rule = PackedRule::kWritableEntryPoint, .section = 0}));
}

TEST(PackedImageTest, AnExecutableSectionWithoutFileData) {
  ImageHeaders headers = Plain();
  headers.sections.back().raw_size = 0;
  EXPECT_EQ(FindPackedSign(headers), std::nullopt) << "data without file data, as .bss";
  headers.sections.back().characteristics = kCode;
  EXPECT_EQ(FindPackedSign(headers),
            (PackedMatch{.rule = PackedRule::kEmptyExecutableSection, .section = 1}));
  headers.sections.back().virtual_size = 0;
  EXPECT_EQ(FindPackedSign(headers), std::nullopt);
}

// The section of many drivers that holds the entry point.
TEST(PackedImageTest, ADiscardableSectionIsNoWritableEntryPoint) {
  constexpr std::uint32_t kInit = 0xE2000020;  // Code, discardable, executable, readable, writable.
  ImageHeaders headers = Plain();
  headers.sections.front() = MakeSection("INIT", kTextRva, kInit);
  EXPECT_EQ(FindPackedSign(headers), std::nullopt);
  headers.sections.back() = MakeSection(".mock", kTextRva, kWritableCode);
  EXPECT_EQ(FindPackedSign(headers),
            (PackedMatch{.rule = PackedRule::kWritableEntryPoint, .section = 1}))
      << "another section that holds the entry point";
  headers.sections.front() = MakeSection("UPX0", kTextRva, kInit);
  EXPECT_EQ(FindPackedSign(headers), (PackedMatch{.rule = PackedRule::kSectionName, .section = 0}))
      << "a packer's name counts all the same";
}

TEST(PackedImageTest, ADiscardableSectionAndTextbssAreNoEmptyExecutableSection) {
  constexpr std::uint32_t kPad = 0x62000080;  // Uninitialized, discardable, executable, readable.
  constexpr std::uint32_t kTextbss = 0xE00000A0;  // Code, uninitialized, executable, writable.
  for (const Section& passed :
       {MakeSection("Pad2", kDataRva, kPad), MakeSection(".textbss", kDataRva, kTextbss)}) {
    ImageHeaders headers = Plain();
    headers.sections.back() = passed;
    headers.sections.back().raw_size = 0;
    EXPECT_EQ(FindPackedSign(headers), std::nullopt) << passed.characteristics;
    headers.sections.push_back(MakeSection(".mock", kDataRva + kSize, kCode));
    headers.sections.back().raw_size = 0;
    EXPECT_EQ(FindPackedSign(headers),
              (PackedMatch{.rule = PackedRule::kEmptyExecutableSection, .section = 2}))
        << "another empty section";
  }
}

TEST(PackedImageTest, AKnownNameComesBeforeTheOtherRules) {
  ImageHeaders headers = Plain();
  headers.sections.front().characteristics = kWritableCode;
  headers.sections.back() = MakeSection("UPX1", kDataRva, kWritableCode);
  EXPECT_EQ(FindPackedSign(headers), (PackedMatch{.rule = PackedRule::kSectionName, .section = 1}));
  headers.sections.back() = MakeSection(".MPRESS1", kDataRva, kData);  // All 8 bytes, no NUL.
  EXPECT_EQ(FindPackedSign(headers), (PackedMatch{.rule = PackedRule::kSectionName, .section = 1}));
  headers.sections.back() = MakeSection("UPX10", kDataRva, kData);
  EXPECT_EQ(FindPackedSign(headers),
            (PackedMatch{.rule = PackedRule::kWritableEntryPoint, .section = 0}))
      << "the whole name is compared";
}

// The entry point and the characteristics come from the bytes, in both image formats.
TEST(PackedImageTest, ReadsTheRulesFieldsFromAnImage) {
  const Result<ImageHeaders> headers = ParseHeaders(testing::BuildPackedImage());
  ASSERT_TRUE(headers);
  EXPECT_EQ(headers->entry_point, testing::layout::kRdataRva);
  EXPECT_EQ(FindPackedSign(*headers),
            (PackedMatch{.rule = PackedRule::kWritableEntryPoint, .section = 0}));
  testing::ImageSpec spec = testing::MockImageSpec();
  spec.pe32_plus = false;
  testing::ImageOffsets offsets;
  testing::Bytes image = testing::BuildImage(spec, &offsets);
  testing::Put(image, offsets.entry_point, kTextRva);
  const Result<ImageHeaders> pe32 = ParseHeaders(image);
  ASSERT_TRUE(pe32);
  EXPECT_EQ(pe32->entry_point, kTextRva);
  EXPECT_EQ(FindPackedSign(*pe32), std::nullopt);
}

}  // namespace
}  // namespace qi::pe
