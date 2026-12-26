// Version facts: the string table chosen among several languages, what is read of a file, and files
// without a version.

#include "qi/enrich/version_facts.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "pe_builder.h"
#include "qi/enrich/file_facts.h"
#include "qi/pe/pe_image.h"
#include "qi/test_support/result_value.h"

namespace qi::enrich {
namespace {

using test_support::ValueOf;
using Bytes = std::vector<std::byte>;

constexpr std::uint16_t kEnglishUs = 0x0409;
constexpr std::uint16_t kEnglishUk = 0x0809;
constexpr std::uint16_t kGerman = 0x0407;
constexpr std::uint16_t kNeutral = 0;

[[nodiscard]] pe::VersionStringTable TableOf(std::uint16_t language, std::wstring company) {
  return {.language = language,
          .code_page = 0,
          .strings = {{.key = L"CompanyName", .value = std::move(company)}}};
}

// The company chosen among one table per language, each naming its position.
[[nodiscard]] std::wstring ChosenOf(const std::vector<std::uint16_t>& languages) {
  pe::VersionInfo version;
  for (const std::uint16_t language : languages) {
    version.tables.push_back(TableOf(language, std::to_wstring(version.tables.size())));
  }
  return FactsOf(version).company;
}

TEST(VersionFactsTest, TheLanguageOrderIsFixed) {
  EXPECT_EQ(ChosenOf({kGerman, kNeutral, kEnglishUk, kEnglishUs}), L"3");
  EXPECT_EQ(ChosenOf({kGerman, kNeutral, kEnglishUk}), L"2");
  EXPECT_EQ(ChosenOf({kGerman, kNeutral}), L"1");
  constexpr std::uint16_t kFrench = 0x040C;
  EXPECT_EQ(ChosenOf({kGerman, kFrench}), L"0") << "the resource's own order";
  EXPECT_EQ(ChosenOf({}), L"");
}

TEST(VersionFactsTest, ATableWithoutTheStringsIsPassedOver) {
  pe::VersionInfo version;
  version.tables = {
      {.language = kEnglishUs, .code_page = 0, .strings = {{.key = L"FileVersion", .value = L"9"}}},
      TableOf(kGerman, L"Mock\r\nFirma")};
  const VersionFacts facts = FactsOf(version);
  EXPECT_EQ(facts.company, L"Mock\r\nFirma");
  EXPECT_EQ(facts.file_version, L"") << "the chosen table has none";
  version.tables.pop_back();
  EXPECT_EQ(FactsOf(version).file_version, L"9");
}

TEST(VersionFactsTest, SpacesAreNoText) {
  pe::VersionInfo version;
  version.tables = {TableOf(kEnglishUs, L"  "), TableOf(kGerman, L" Mock GmbH \r\n")};
  EXPECT_EQ(FactsOf(version).company, L"Mock GmbH");
}

// The facts of `bytes` as a file.
[[nodiscard]] VersionFacts FactsIn(const Bytes& bytes) {
  return ValueOf(ReadVersionFacts(
                     bytes.size(),
                     [&bytes](pe::FileRange range) -> Result<Bytes> {
                       const auto start = bytes.begin() + static_cast<std::ptrdiff_t>(range.offset);
                       return Bytes(start, start + static_cast<std::ptrdiff_t>(range.size));
                     }))
      .value_or(VersionFacts{});
}

// A resource compiler writes one version resource per language, sorted by language: German comes
// before US English.
TEST(VersionFactsTest, TheLanguageOrderHoldsAmongVersionResources) {
  pe::testing::VersionBlock german = pe::testing::MockVersion();
  german.children.at(0).children = {pe::testing::Node(
      L"040704B0", {pe::testing::StringEntry(L"CompanyName", L"Deutsche Mock GmbH")})};
  pe::testing::ImageSpec spec = pe::testing::MockImageSpec();
  spec.others.push_back({.language = kGerman, .bytes = Encode(german)});
  EXPECT_EQ(FactsIn(pe::testing::BuildImage(spec)).company, L"Mock Company");
  spec.version.reset();
  EXPECT_EQ(FactsIn(pe::testing::BuildImage(spec)).company, L"Deutsche Mock GmbH");
}

// The fixed version comes before the string, which its author can set to anything.
TEST(VersionFactsTest, TheFileVersionIsTheFixedOne) {
  pe::testing::VersionBlock version = pe::testing::MockVersion();
  pe::testing::VersionBlock& text = version.children.at(0).children.at(0).children.at(2);
  ASSERT_EQ(text.key, L"FileVersion");
  text.text_value = L"9.9 mock";
  pe::testing::ImageSpec spec = pe::testing::MockImageSpec();
  spec.version = Encode(version);
  EXPECT_EQ(FactsIn(pe::testing::BuildImage(spec)).file_version, L"1.2.3.4");
  version.value.clear();  // No fixed version.
  spec.version = Encode(version);
  EXPECT_EQ(FactsIn(pe::testing::BuildImage(spec)).file_version, L"9.9 mock");
}

// The whole path from the bytes of an image, and the size of the reads of a large one.
TEST(VersionFactsTest, ALargeFileIsReadInSmallParts) {
  const Bytes image = pe::testing::BuildImage(pe::testing::MockImageSpec());
  constexpr std::uint64_t kFileSize = std::uint64_t{1} << 33U;
  std::uint64_t most = 0;
  const Result<VersionFacts> facts =
      ReadVersionFacts(kFileSize, [&image, &most](pe::FileRange range) -> Result<Bytes> {
        most = std::max(most, range.size);
        // Zeros after the image, as far as a read goes.
        Bytes part(static_cast<std::size_t>(range.size));
        const auto start = std::min<std::uint64_t>(range.offset, image.size());
        const auto count = std::min<std::uint64_t>(range.size, image.size() - start);
        std::ranges::copy_n(image.begin() + static_cast<std::ptrdiff_t>(start),
                            static_cast<std::ptrdiff_t>(count), part.begin());
        return part;
      });
  EXPECT_EQ(ValueOf(facts), (VersionFacts{.company = L"Mock Company",
                                          .description = L"Mock tool",
                                          .product = {},
                                          .file_version = L"1.2.3.4"}));
  constexpr std::uint64_t kMostAtOnce = std::uint64_t{64} << 10U;
  EXPECT_EQ(most, kMostAtOnce);
}

TEST(VersionFactsTest, AFileWithoutAVersionHasEmptyFacts) {
  EXPECT_EQ(FactsIn(Bytes(3, std::byte{1})), VersionFacts{});
  EXPECT_EQ(FactsIn({}), VersionFacts{});
  pe::testing::ImageSpec bare = pe::testing::MockImageSpec();
  bare.version.reset();
  EXPECT_EQ(FactsIn(pe::testing::BuildImage(bare)), VersionFacts{});
}

}  // namespace
}  // namespace qi::enrich
