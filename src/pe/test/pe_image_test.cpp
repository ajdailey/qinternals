// The PE parsers over images and version resources built in memory (pe_builder.h): valid images,
// every truncation, huge counts, overlapping tables and odd version lengths.

#include "qi/pe/pe_image.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pe_builder.h"
#include "qi/test_support/result_value.h"

namespace qi::pe {
namespace {

using test_support::ValueOf;
using testing::BuildImage;
using testing::Bytes;
using testing::Encode;
using testing::ImageOffsets;
using testing::MockImageSpec;
using testing::MockVersion;
using testing::Put;

constexpr std::uint32_t kSizeOfImage = 0x3000;
constexpr std::uint16_t kLanguageEnglish = 0x0409;
constexpr std::uint16_t kLanguageGerman = 0x0407;
constexpr std::uint16_t kCodePageUnicode = 0x04B0;

[[nodiscard]] std::span<const std::byte> View(const Bytes& bytes) { return bytes; }

constexpr std::size_t kNotFound = static_cast<std::size_t>(-1);

// The offset of the version block whose key is `key` (its UTF-16 key follows the 6-byte header),
// or kNotFound.
[[nodiscard]] std::size_t BlockWithKey(const Bytes& bytes, const std::wstring& key) {
  Bytes pattern;
  testing::AppendUtf16(pattern, key);
  for (std::size_t at = testing::layout::kBlockHeaderSize; at + pattern.size() <= bytes.size();
       at += 2) {
    if (std::equal(pattern.begin(), pattern.end(),
                   bytes.begin() + static_cast<std::ptrdiff_t>(at))) {
      return at - testing::layout::kBlockHeaderSize;
    }
  }
  return kNotFound;
}

TEST(PeImageTest, ParsesPe32PlusHeaders) {
  const Bytes image = BuildImage(MockImageSpec());
  const Result<ImageHeaders> headers = ParseHeaders(View(image));
  ASSERT_TRUE(headers);
  EXPECT_EQ(headers->machine, testing::kMachineX64);
  EXPECT_TRUE(headers->pe32_plus);
  EXPECT_EQ(headers->image_base, testing::kMockImageBase);
  EXPECT_EQ(headers->size_of_image, kSizeOfImage);
  EXPECT_EQ(headers->time_date_stamp, testing::kMockTimeStamp);
  EXPECT_TRUE(headers->dynamic_base());
  ASSERT_EQ(headers->sections.size(), 2U);
  EXPECT_EQ(std::string(headers->sections.at(1).name.data(), 5), ".rsrc");
}

TEST(PeImageTest, ParsesPe32Headers) {
  testing::ImageSpec spec = MockImageSpec();
  spec.pe32_plus = false;
  spec.machine = testing::kMachineX86;
  spec.image_base = testing::kMockImageBase32;
  spec.dll_characteristics = 0;
  const Bytes image = BuildImage(spec);
  const Result<ImageHeaders> headers = ParseHeaders(View(image));
  ASSERT_TRUE(headers);
  EXPECT_FALSE(headers->pe32_plus);
  EXPECT_EQ(headers->machine, testing::kMachineX86);
  EXPECT_EQ(headers->image_base, testing::kMockImageBase32);
  EXPECT_FALSE(headers->dynamic_base());
  EXPECT_EQ(ValueOf(ExportNames(View(image), *headers)),
            (std::vector<std::string>{"MockAlpha", "MockBeta", "MockGamma"}));
}

TEST(PeImageTest, ReadsExportNamesAndTheVersionResource) {
  const Bytes image = BuildImage(MockImageSpec());
  const Result<ImageHeaders> headers = ParseHeaders(View(image));
  ASSERT_TRUE(headers);
  EXPECT_EQ(ValueOf(ExportNames(View(image), *headers)),
            (std::vector<std::string>{"MockAlpha", "MockBeta", "MockGamma"}));
  const Result<std::span<const std::byte>> resource = FindVersionResource(View(image), *headers);
  ASSERT_TRUE(resource);
  const Result<VersionInfo> version = ParseVersionResource(*resource);
  ASSERT_TRUE(version);
  ASSERT_TRUE(version->fixed);
  const FixedFileInfo fixed = version->fixed.value_or(FixedFileInfo{});
  EXPECT_EQ(fixed.file_version, testing::kMockFileVersion);
  EXPECT_EQ(fixed.product_version, testing::kMockProductVersion);
  EXPECT_EQ(fixed.file_os, testing::kMockFileOs);
  ASSERT_EQ(version->tables.size(), 2U);
  EXPECT_EQ(version->tables.at(0).language, kLanguageEnglish);
  EXPECT_EQ(version->tables.at(0).code_page, kCodePageUnicode);
  EXPECT_EQ(version->tables.at(0).strings,
            (std::vector<VersionString>{{.key = L"CompanyName", .value = L"Mock Company"},
                                        {.key = L"FileDescription", .value = L"Mock tool"},
                                        {.key = L"FileVersion", .value = L"1.2.3.4"}}));
  EXPECT_EQ(version->tables.at(1).language, kLanguageGerman);
  EXPECT_EQ(version->tables.at(1).strings,
            (std::vector<VersionString>{{.key = L"FileDescription", .value = L"Mock Werkzeug"}}));
}

// The export names from the bytes of the export data directory alone, at their place in the file.
TEST(PeImageTest, ReadsExportNamesFromTheirFileRange) {
  ImageOffsets offsets;
  const Bytes image = BuildImage(MockImageSpec(), &offsets);
  Result<ImageHeaders> headers = ParseHeaders(View(image));
  ASSERT_TRUE(headers);
  // The builder's directory size covers the directory alone; a linker's covers the names too.
  headers->export_directory.size = headers->sections.front().raw_size;
  const FileRange range = ExportFileRange(*headers).value_or(FileRange{});
  EXPECT_EQ(range.offset, offsets.export_directory);
  ASSERT_GT(range.size, 0U);
  const std::span<const std::byte> block = View(image).subspan(
      static_cast<std::size_t>(range.offset), static_cast<std::size_t>(range.size));
  const std::vector<std::string> names{"MockAlpha", "MockBeta", "MockGamma"};
  EXPECT_EQ(ValueOf(ExportNamesInBlock(block, *headers)), names);
  // Every cut of the block is refused, or still holds every name (the padding after them).
  for (std::size_t size = 0; size < block.size(); ++size) {
    const Bytes cut(block.begin(), block.begin() + static_cast<std::ptrdiff_t>(size));
    const Result<std::vector<std::string>> read = ExportNamesInBlock(View(cut), *headers);
    if (read) {
      EXPECT_EQ(*read, names) << size;
    } else {
      EXPECT_EQ(read.error().code(), kErrorBadExeFormat) << size;
    }
  }
}

TEST(PeImageTest, AnExportDirectoryOutsideItsSectionHasNoFileRange) {
  const Bytes image = BuildImage(MockImageSpec());
  Result<ImageHeaders> headers = ParseHeaders(View(image));
  ASSERT_TRUE(headers);
  headers->export_directory.size = headers->sections.front().raw_size + 1;
  EXPECT_FALSE(ExportFileRange(*headers));
  headers->export_directory = {};
  EXPECT_FALSE(ExportFileRange(*headers)) << "no exports";
}

TEST(PeImageTest, AnImageWithoutResourcesHasNoVersion) {
  testing::ImageSpec spec = MockImageSpec();
  spec.version.reset();
  spec.exports.clear();
  const Bytes image = BuildImage(spec);
  const Result<ImageHeaders> headers = ParseHeaders(View(image));
  ASSERT_TRUE(headers);
  EXPECT_EQ(ValueOf(ExportNames(View(image), *headers)), std::vector<std::string>{});
  const Result<std::span<const std::byte>> resource = FindVersionResource(View(image), *headers);
  ASSERT_FALSE(resource);
  EXPECT_EQ(resource.error().code(), kErrorResourceTypeNotFound);
}

// Every prefix of a valid image: each call fails or succeeds without reading past the prefix
// (ASan in the asan preset), and a prefix that cuts the headers fails with kErrorBadExeFormat.
TEST(PeImageTest, EveryTruncationFailsCleanly) {
  ImageOffsets offsets;
  const Bytes image = BuildImage(MockImageSpec(), &offsets);
  const std::size_t headers_end = offsets.first_section + (testing::layout::kSectionCount *
                                                           testing::layout::kSectionHeaderSize);
  for (std::size_t size = 0; size < image.size(); ++size) {
    // A copy of exactly `size` bytes, so ASan reports a read past it.
    const Bytes prefix(image.begin(), image.begin() + static_cast<std::ptrdiff_t>(size));
    const Result<ImageHeaders> headers = ParseHeaders(View(prefix));
    if (!headers) {
      EXPECT_EQ(headers.error().code(), kErrorBadExeFormat) << size;
      continue;
    }
    EXPECT_GE(size, headers_end) << "headers parsed from a cut section table";
    const Result<std::vector<std::string>> names = ExportNames(View(prefix), *headers);
    const Result<std::span<const std::byte>> resource = FindVersionResource(View(prefix), *headers);
    if (resource) {
      const Result<VersionInfo> version = ParseVersionResource(*resource);
      if (!version) {
        EXPECT_EQ(version.error().code(), kErrorInvalidData) << size;
      }
    }
    if (!names) {
      EXPECT_EQ(names.error().code(), kErrorBadExeFormat) << size;
    }
  }
}

TEST(PeImageTest, HugeCountsFailWithoutAllocating) {
  ImageOffsets offsets;
  Bytes sections = BuildImage(MockImageSpec(), &offsets);
  Put(sections, offsets.number_of_sections, testing::layout::kHugeCount16);
  const Result<ImageHeaders> too_many = ParseHeaders(View(sections));
  ASSERT_FALSE(too_many);
  EXPECT_EQ(too_many.error().code(), kErrorBadExeFormat);

  Bytes names = BuildImage(MockImageSpec(), &offsets);
  Put(names, offsets.export_directory + testing::layout::kExportNamesField,
      testing::layout::kHugeCount32);
  const Result<ImageHeaders> headers = ParseHeaders(View(names));
  ASSERT_TRUE(headers);
  const Result<std::vector<std::string>> exports = ExportNames(View(names), *headers);
  ASSERT_FALSE(exports);
  EXPECT_EQ(exports.error().code(), kErrorBadExeFormat);

  // Every name RVA at one long name: the copies would pass the file's size.
  constexpr std::size_t kLongName = 3000;
  constexpr std::size_t kRepeats = 10;
  testing::ImageSpec repeated = MockImageSpec();
  repeated.exports.assign(kRepeats, "a");
  repeated.exports.front() = std::string(kLongName, 'x');
  Bytes amplified = BuildImage(repeated, &offsets);
  const std::size_t table = offsets.export_directory + testing::layout::kExportDirectorySize;
  std::uint32_t long_name_rva = 0;
  std::memcpy(&long_name_rva, &amplified.at(table), sizeof(long_name_rva));
  for (std::size_t i = 1; i < kRepeats; ++i) {
    Put(amplified, table + (i * testing::layout::kNameRvaSize), long_name_rva);
  }
  const Result<ImageHeaders> amplified_headers = ParseHeaders(View(amplified));
  ASSERT_TRUE(amplified_headers);
  const Result<std::vector<std::string>> copies = ExportNames(View(amplified), *amplified_headers);
  ASSERT_FALSE(copies);
  EXPECT_EQ(copies.error().code(), kErrorBadExeFormat);

  // One name more than ordinals allow, each one byte: within the table and copy bounds, so only
  // the name cap refuses it.
  testing::ImageSpec too_many_names = MockImageSpec();
  too_many_names.exports.assign(std::size_t{kMaxExportNames} + 1, "a");
  const Bytes many = BuildImage(too_many_names);
  const Result<ImageHeaders> many_headers = ParseHeaders(View(many));
  ASSERT_TRUE(many_headers);
  const Result<std::vector<std::string>> capped = ExportNames(View(many), *many_headers);
  ASSERT_FALSE(capped);
  EXPECT_EQ(capped.error().code(), kErrorBadExeFormat);

  // 65,535 named and 65,535 ID entries in the root resource directory.
  Bytes resources = BuildImage(MockImageSpec(), &offsets);
  constexpr std::size_t kNamedEntriesField = 12;
  Put(resources, offsets.resource_root + kNamedEntriesField, testing::layout::kHugeCount16);
  Put(resources, offsets.resource_root + testing::layout::kIdEntriesField,
      testing::layout::kHugeCount16);
  const Result<ImageHeaders> resource_headers = ParseHeaders(View(resources));
  ASSERT_TRUE(resource_headers);
  const Result<std::span<const std::byte>> version =
      FindVersionResource(View(resources), *resource_headers);
  ASSERT_FALSE(version);
  EXPECT_EQ(version.error().code(), kErrorBadExeFormat);
}

TEST(PeImageTest, OverlappingAndOutsideTablesStayInsideTheFile) {
  ImageOffsets offsets;
  // The name table points at the export directory itself: the names read are its bytes.
  Bytes overlap = BuildImage(MockImageSpec(), &offsets);
  Put(overlap, offsets.export_directory + testing::layout::kExportTableField,
      testing::layout::kRdataRva);
  const Result<ImageHeaders> headers = ParseHeaders(View(overlap));
  ASSERT_TRUE(headers);
  const Result<std::vector<std::string>> names = ExportNames(View(overlap), *headers);
  if (!names) {
    EXPECT_EQ(names.error().code(), kErrorBadExeFormat);
  }

  // The .rsrc section's file data starts past the end of the file.
  Bytes outside = BuildImage(MockImageSpec(), &offsets);
  const std::size_t rsrc = offsets.first_section + testing::layout::kSectionHeaderSize;
  constexpr std::uint32_t kPastTheFile = 0x7FFFFFF0;
  Put(outside, rsrc + testing::layout::kSectionRawOffset, kPastTheFile);
  const Result<ImageHeaders> outside_headers = ParseHeaders(View(outside));
  ASSERT_TRUE(outside_headers);
  const Result<std::span<const std::byte>> version =
      FindVersionResource(View(outside), *outside_headers);
  ASSERT_FALSE(version);
  EXPECT_EQ(version.error().code(), kErrorBadExeFormat);

  // The language level's entry points back at the root: the wrong kind at the data level.
  Bytes loop = BuildImage(MockImageSpec(), &offsets);
  Put(loop,
      offsets.resource_root + testing::layout::kLanguageLevel + testing::layout::kEntryOffsetField,
      testing::layout::kSubdirectory);
  const Result<ImageHeaders> loop_headers = ParseHeaders(View(loop));
  ASSERT_TRUE(loop_headers);
  const Result<std::span<const std::byte>> looped = FindVersionResource(View(loop), *loop_headers);
  ASSERT_FALSE(looped);
  EXPECT_EQ(looped.error().code(), kErrorBadExeFormat);
}

// The directory is a file offset, and says what the file has even when it is cut short.
TEST(PeImageTest, ReadsWhereTheCertificateTableIs) {
  constexpr std::uint32_t kOffset = 0x12345678;
  constexpr std::uint32_t kSize = 0x100;
  for (const bool pe32_plus : {true, false}) {
    testing::ImageSpec spec = MockImageSpec();
    spec.pe32_plus = pe32_plus;
    ImageOffsets offsets;
    Bytes image = BuildImage(spec, &offsets);
    const Result<ImageHeaders> without = ParseHeaders(View(image));
    ASSERT_TRUE(without);
    EXPECT_EQ(without->certificate_table.size, 0U);
    Put(image, offsets.certificate_table, kOffset);
    Put(image, offsets.certificate_table + sizeof(std::uint32_t), kSize);
    const Result<ImageHeaders> headers = ParseHeaders(View(image));
    ASSERT_TRUE(headers);
    EXPECT_EQ(headers->certificate_table.offset, kOffset);
    EXPECT_EQ(headers->certificate_table.size, kSize);
  }
}

// Among several version resources of one name, the language order chooses, not the place.
TEST(PeImageTest, TheLanguageOrderChoosesTheVersionResource) {
  constexpr std::uint32_t kEnglishUk = 0x0809;
  constexpr std::uint32_t kNeutral = 0;
  constexpr std::uint32_t kFrench = 0x040C;
  constexpr std::uint32_t kNamed = 0x80000000U;  // A name instead of an ID.
  const auto chosen =
      [](const std::vector<std::uint32_t>& languages) -> std::optional<std::uint32_t> {
    testing::ImageSpec spec = MockImageSpec();
    spec.version.reset();
    for (const std::uint32_t language : languages) {
      Bytes own;
      Put(own, 0, language);
      spec.others.push_back({.language = language, .bytes = own});
    }
    const Bytes image = BuildImage(spec);
    const Result<ImageHeaders> headers = ParseHeaders(View(image));
    if (!headers) {
      return std::nullopt;
    }
    const auto found = ValueOf(FindVersionResource(View(image), *headers));
    if (!found || found->size() != sizeof(std::uint32_t)) {
      return std::nullopt;
    }
    std::uint32_t language = 0;
    std::memcpy(&language, found->data(), sizeof(language));
    return language;
  };
  EXPECT_EQ(chosen({kNeutral, kLanguageGerman, kLanguageEnglish, kEnglishUk}), kLanguageEnglish);
  EXPECT_EQ(chosen({kNeutral, kLanguageGerman, kEnglishUk}), kEnglishUk);
  EXPECT_EQ(chosen({kNeutral, kLanguageGerman}), kNeutral);
  EXPECT_EQ(chosen({kLanguageGerman, kFrench}), kLanguageGerman) << "the first of equals";
  EXPECT_EQ(chosen({kNamed, kFrench}), kFrench);
  EXPECT_EQ(chosen({kNamed}), kNamed);
}

// A file read piece by piece gives the same resource, with small reads whatever its size.
TEST(PeImageTest, TheVersionResourceIsReadWithoutTheWholeFile) {
  ImageOffsets offsets;
  const Bytes image = BuildImage(MockImageSpec(), &offsets);
  const Result<ImageHeaders> headers = ParseHeaders(View(image));
  ASSERT_TRUE(headers);
  std::uint64_t most = 0;
  const ReadRange read = [&image, &most](FileRange range) -> Result<Bytes> {
    most = std::max(most, range.size);
    const auto start = image.begin() + static_cast<std::ptrdiff_t>(range.offset);
    return Bytes(start, start + static_cast<std::ptrdiff_t>(range.size));
  };
  const Result<Bytes> resource = ReadVersionResource(*headers, image.size(), read);
  ASSERT_TRUE(resource);
  EXPECT_EQ(*resource, Encode(MockVersion()));
  EXPECT_EQ(most, resource->size()) << "the directories are smaller";

  // A resource longer than a version can be is read as far as one can.
  testing::ImageSpec long_spec = MockImageSpec();
  long_spec.version = Encode(MockVersion());
  long_spec.version->resize(static_cast<std::size_t>(kMaxVersionResource) + 1);
  const Bytes long_image = BuildImage(long_spec);
  const Result<ImageHeaders> long_headers = ParseHeaders(View(long_image));
  ASSERT_TRUE(long_headers);
  most = 0;
  const Result<Bytes> part = ReadVersionResource(
      *long_headers, long_image.size(), [&long_image, &most](FileRange range) -> Result<Bytes> {
        most = std::max(most, range.size);
        const auto start = long_image.begin() + static_cast<std::ptrdiff_t>(range.offset);
        return Bytes(start, start + static_cast<std::ptrdiff_t>(range.size));
      });
  ASSERT_TRUE(part);
  EXPECT_EQ(part->size(), kMaxVersionResource);
  EXPECT_EQ(most, kMaxVersionResource);

  // The file's error, and a file that ended since its size was read.
  const auto failing = [](FileRange /*range*/) -> Result<Bytes> {
    return std::unexpected(Error::Win32(kErrorInvalidData, L"mock read"));
  };
  const Result<Bytes> failed = ReadVersionResource(*headers, image.size(), failing);
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error().operation(), L"mock read");
  const Result<Bytes> cut = ReadVersionResource(
      *headers, image.size(), [](FileRange /*range*/) -> Result<Bytes> { return Bytes(); });
  ASSERT_FALSE(cut);
  EXPECT_EQ(cut.error().code(), kErrorBadExeFormat);
}

TEST(PeImageTest, VersionValueLengthsInBytesOrCharactersReadTheSameText) {
  testing::VersionBlock in_bytes = MockVersion();
  testing::VersionBlock& entry = in_bytes.children.at(0).children.at(0).children.at(0);
  entry.value_length = static_cast<std::uint16_t>((entry.text_value.size() + 1) * 2);
  testing::VersionBlock no_nul = MockVersion();
  no_nul.children.at(0).children.at(0).children.at(0).value_length =
      static_cast<std::uint16_t>(entry.text_value.size());
  // wType 0, the length in characters.
  testing::VersionBlock binary = MockVersion();
  testing::VersionBlock& untyped = binary.children.at(0).children.at(0).children.at(0);
  untyped.text = false;
  testing::AppendUtf16(untyped.value, untyped.text_value);
  untyped.value_length = static_cast<std::uint16_t>(untyped.text_value.size() + 1);
  const Result<VersionInfo> expected = ParseVersionResource(Encode(MockVersion()));
  ASSERT_TRUE(expected);
  EXPECT_EQ(ValueOf(ParseVersionResource(Encode(in_bytes))), expected);
  EXPECT_EQ(ValueOf(ParseVersionResource(Encode(no_nul))), expected);
  EXPECT_EQ(ValueOf(ParseVersionResource(Encode(binary))), expected);
}

TEST(PeImageTest, VersionBlocksWithOddLengthsParseOrFailWithInvalidData) {
  // An odd wLength on a String whose length ends 2 bytes past a boundary: the next sibling
  // still starts at the next 4-byte boundary.
  Bytes odd = Encode(MockVersion());
  const std::size_t company = BlockWithKey(odd, L"CompanyName");
  ASSERT_NE(company, kNotFound);
  std::uint16_t length = 0;
  std::memcpy(&length, &odd.at(company), sizeof(length));
  ASSERT_EQ(length % 4, 2U);
  Put(odd, company, static_cast<std::uint16_t>(length + 1));
  EXPECT_EQ(ValueOf(ParseVersionResource(odd)),
            ValueOf(ParseVersionResource(Encode(MockVersion()))));

  // The root's wLength runs past the resource.
  Bytes past = Encode(MockVersion());
  Put(past, 0, static_cast<std::uint16_t>(past.size() + 2));
  const Result<VersionInfo> past_parent = ParseVersionResource(past);
  ASSERT_FALSE(past_parent);
  EXPECT_EQ(past_parent.error().code(), kErrorInvalidData);

  // A child with wLength 0 cannot advance.
  Bytes zero = Encode(MockVersion());
  const std::size_t file_info = BlockWithKey(zero, L"StringFileInfo");
  ASSERT_NE(file_info, kNotFound);
  Put(zero, file_info, std::uint16_t{0});
  const Result<VersionInfo> zero_child = ParseVersionResource(zero);
  ASSERT_FALSE(zero_child);
  EXPECT_EQ(zero_child.error().code(), kErrorInvalidData);

  // Every truncation of a valid resource fails with kErrorInvalidData or parses.
  const Bytes whole = Encode(MockVersion());
  for (std::size_t size = 0; size < whole.size(); ++size) {
    const Bytes prefix(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(size));
    const Result<VersionInfo> cut = ParseVersionResource(prefix);
    if (!cut) {
      EXPECT_EQ(cut.error().code(), kErrorInvalidData) << size;
    }
  }
}

TEST(PeImageTest, VersionRootAndTableKeysAreChecked) {
  testing::VersionBlock wrong_root = MockVersion();
  wrong_root.key = L"VS_MOCK_INFO";
  const Result<VersionInfo> refused = ParseVersionResource(Encode(wrong_root));
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code(), kErrorInvalidData);

  testing::VersionBlock bad_key = MockVersion();
  bad_key.children.at(0).children.at(1).key = L"0407XXB0";
  const Result<VersionInfo> skipped = ParseVersionResource(Encode(bad_key));
  ASSERT_TRUE(skipped);
  ASSERT_EQ(skipped->tables.size(), 1U);
  EXPECT_EQ(skipped->tables.at(0).language, kLanguageEnglish);

  testing::VersionBlock no_fixed = MockVersion();
  no_fixed.value.clear();
  const Result<VersionInfo> without = ParseVersionResource(Encode(no_fixed));
  ASSERT_TRUE(without);
  EXPECT_FALSE(without->fixed);
  EXPECT_EQ(without->tables.size(), 2U);
}

}  // namespace
}  // namespace qi::pe
