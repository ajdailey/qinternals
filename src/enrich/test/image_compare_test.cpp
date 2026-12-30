// CompareImage over a made-up image and its "memory": the same bytes at the file's base, at another
// base with the relocations applied, the parts the loader writes, a patched byte and an image that
// cannot be relocated.

#include "image_compare.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "image_relocations.h"
#include "pe_builder.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/file_source.h"
#include "qi/native/process_image.h"
#include "qi/pe/pe_image.h"

namespace qi::enrich::detail {
namespace {

constexpr std::uint64_t kFileBase = 0x140000000;
constexpr std::uint64_t kLoadedBase = 0x7FF600000000;
constexpr std::uint32_t kHeaderSize = 0x200;
constexpr std::uint32_t kTextRva = 0x1000;
constexpr std::uint32_t kTextOffset = 0x200;
constexpr std::uint32_t kTextSize = 0x100;
constexpr std::uint32_t kRelocRva = 0x2000;
constexpr std::uint32_t kRelocOffset = 0x300;
constexpr std::uint32_t kRelocSize = 12;
constexpr std::uint32_t kPointerRva = kTextRva + 0x10;  // A DIR64 value in .text.
constexpr std::uint32_t kIatRva = kTextRva + 0x80;      // The import address table, 16 bytes.
constexpr std::uint32_t kIatSize = 16;
constexpr std::uint64_t kImageBaseField = 0x98;  // In the headers.
constexpr std::uint32_t kFileSize = 0x400;
constexpr std::uint16_t kDir64 = 0xA000;
constexpr std::size_t kFill = 7;                  // The file's bytes: their offset times this.
constexpr std::size_t kEntries = 8;               // Where a relocation block's entries start.
constexpr std::uint32_t kErrorPartialCopy = 299;  // ERROR_PARTIAL_COPY
constexpr std::byte kWritten{0xEE};

// The file: headers, a code section with one DIR64 pointer, and its relocation block.
struct MockImage {
  pe::ImageHeaders headers;
  std::vector<std::byte> file = std::vector<std::byte>(kFileSize);
  mutable int relocation_reads = 0;  // Of the relocation directory, by Compare.

  MockImage() {
    headers.image_base = kFileBase;
    headers.size_of_headers = kHeaderSize;
    headers.image_base_field = {.offset = kImageBaseField, .size = sizeof(std::uint64_t)};
    headers.import_address_table = {.rva = kIatRva, .size = kIatSize};
    headers.base_relocations = {.rva = kRelocRva, .size = kRelocSize};
    headers.sections = {{.name = {'.', 't', 'e', 'x', 't'},
                         .virtual_address = kTextRva,
                         .virtual_size = kTextSize,
                         .raw_offset = kTextOffset,
                         .raw_size = kTextSize,
                         .characteristics = pe::kSectionExecutable},
                        {.name = {'.', 'r', 'e', 'l', 'o', 'c'},
                         .virtual_address = kRelocRva,
                         .virtual_size = kRelocSize,
                         .raw_offset = kRelocOffset,
                         .raw_size = kRelocSize,
                         .characteristics = 0}};
    for (std::size_t i = 0; i < file.size(); ++i) {
      file.at(i) = static_cast<std::byte>(i * kFill);
    }
    Put(kImageBaseField, kFileBase);
    Put(kTextOffset + (kPointerRva - kTextRva), kFileBase + kTextRva);
    const std::uint32_t page = kTextRva;
    std::memcpy(std::span(file).subspan(kRelocOffset).data(), &page, sizeof(page));
    std::memcpy(std::span(file).subspan(kRelocOffset + 4).data(), &kRelocSize, sizeof(kRelocSize));
    const std::array<std::uint16_t, 2> entries{
        static_cast<std::uint16_t>(kDir64 | (kPointerRva - kTextRva)), 0};  // Then ABSOLUTE.
    std::memcpy(std::span(file).subspan(kRelocOffset + kEntries).data(), entries.data(),
                sizeof(entries));
  }
  void Put(std::size_t at, std::uint64_t value) {
    std::memcpy(std::span(file).subspan(at).data(), &value, sizeof(value));
  }
  // The image as the loader maps it at `base`: by RVA, relocated.
  [[nodiscard]] std::vector<std::byte> Loaded(std::uint64_t base) const {
    std::vector<std::byte> memory(kRelocRva + kRelocSize);
    std::copy_n(file.begin(), kHeaderSize, memory.begin());
    std::copy_n(file.begin() + kTextOffset, kTextSize, memory.begin() + kTextRva);
    const std::uint64_t value = base + kTextRva;
    std::memcpy(std::span(memory).subspan(kPointerRva).data(), &value, sizeof(value));
    std::memcpy(std::span(memory).subspan(kImageBaseField).data(), &base, sizeof(base));
    return memory;
  }
  [[nodiscard]] Result<std::optional<ImageDifference>> Compare(
      const std::vector<std::byte>& memory, std::uint64_t base,
      const CompareOptions& options = {}) const {
    FileRelocations relocated;
    return CompareWith(relocated, memory, base, options);
  }
  // As one of several images of the file, which share `relocated`.
  [[nodiscard]] Result<std::optional<ImageDifference>> CompareWith(
      FileRelocations& relocated, const std::vector<std::byte>& memory, std::uint64_t base,
      const CompareOptions& options = {}) const {
    return CompareImage(
        headers, file.size(),
        [this](pe::FileRange range) -> Result<std::vector<std::byte>> {
          relocation_reads += range.offset == kRelocOffset ? 1 : 0;
          const auto begin = file.begin() + static_cast<std::ptrdiff_t>(range.offset);
          return std::vector<std::byte>(begin, begin + static_cast<std::ptrdiff_t>(range.size));
        },
        relocated,
        [&memory](std::uint32_t rva, std::uint32_t size) -> Result<std::vector<std::byte>> {
          if (std::size_t{rva} + size > memory.size()) {
            return std::unexpected(Error::Win32(kErrorPartialCopy, L"mock partial copy"));
          }
          return std::vector<std::byte>(memory.begin() + rva, memory.begin() + rva + size);
        },
        base, {}, options);
  }
};

TEST(CompareImageTest, AnImageAtItsOwnOrAnotherBaseMatchesItsFile) {
  const MockImage image;
  EXPECT_EQ(image.Compare(image.Loaded(kFileBase), kFileBase), std::nullopt);
  EXPECT_EQ(image.Compare(image.Loaded(kLoadedBase), kLoadedBase), std::nullopt)
      << "relocated, ImageBase set to the base";
}

// A process can map its file 1,024 times: the relocations are read once for all of them, and not
// for an image at the file's own base.
TEST(CompareImageTest, TheRelocationsAreReadOnceForEveryImageOfAFile) {
  constexpr std::uint64_t kApart = 0x10000;
  const MockImage image;
  FileRelocations relocated;
  EXPECT_EQ(image.CompareWith(relocated, image.Loaded(kFileBase), kFileBase), std::nullopt);
  EXPECT_EQ(image.relocation_reads, 0);
  for (const std::uint64_t base : {kLoadedBase, kLoadedBase + kApart, kLoadedBase + (2 * kApart)}) {
    EXPECT_EQ(image.CompareWith(relocated, image.Loaded(base), base), std::nullopt);
  }
  EXPECT_EQ(image.relocation_reads, 1);
}

// Relocations that do not parse are the error of each moved image, read once too.
TEST(CompareImageTest, RelocationsThatDoNotParseFailEveryMovedImage) {
  MockImage image;
  image.Put(kRelocOffset, 0);  // A block of 0 bytes.
  FileRelocations relocated;
  for (int i = 0; i < 2; ++i) {
    const auto found = image.CompareWith(relocated, image.Loaded(kLoadedBase), kLoadedBase);
    EXPECT_EQ(found ? 0U : found.error().code(), pe::kErrorBadExeFormat);
  }
  EXPECT_EQ(image.relocation_reads, 1);
  EXPECT_EQ(image.CompareWith(relocated, image.Loaded(kFileBase), kFileBase), std::nullopt);
}

// A value the table names twice is kept once and gets the base's difference twice.
TEST(CompareImageTest, ARepeatedRelocationIsKeptOnceWithItsCount) {
  MockImage image;
  const std::array<std::uint16_t, 2> entries{
      static_cast<std::uint16_t>(kDir64 | (kPointerRva - kTextRva)),
      static_cast<std::uint16_t>(kDir64 | (kPointerRva - kTextRva))};
  std::memcpy(std::span(image.file).subspan(kRelocOffset + kEntries).data(), entries.data(),
              sizeof(entries));
  std::vector<std::byte> memory = image.Loaded(kLoadedBase);
  const std::uint64_t twice = kFileBase + kTextRva + (2 * (kLoadedBase - kFileBase));
  std::memcpy(std::span(memory).subspan(kPointerRva).data(), &twice, sizeof(twice));
  FileRelocations relocated;
  EXPECT_EQ(image.CompareWith(relocated, memory, kLoadedBase), std::nullopt);
  const auto named = relocated.Base(image.headers, image.file.size(), {});
  ASSERT_TRUE(named);
  ASSERT_EQ(named->size(), 1U);
  EXPECT_EQ(named->front(), (RelocatedValue{.rva = kPointerRva, .times = 2, .width = 8}));
}

// The import address table and ImageBase are left out after the relocations, so a relocation
// inside the table changes nothing; another relocation type's bytes are left out too.
TEST(CompareImageTest, WhatTheLoaderWritesIsLeftOut) {
  MockImage image;
  std::vector<std::byte> memory = image.Loaded(kLoadedBase);
  std::fill_n(memory.begin() + kIatRva, kIatSize, kWritten);
  EXPECT_EQ(image.Compare(memory, kLoadedBase), std::nullopt) << "the import address table";
  image.headers.import_address_table = {.rva = kPointerRva, .size = sizeof(std::uint64_t)};
  memory = image.Loaded(kLoadedBase);
  std::fill_n(memory.begin() + kPointerRva, sizeof(std::uint64_t), kWritten);
  EXPECT_EQ(image.Compare(memory, kLoadedBase), std::nullopt) << "a relocation inside the table";
  MockImage other;
  constexpr std::uint16_t kHighAdj = 0x4000;
  const auto entry = static_cast<std::uint16_t>(kHighAdj | (kPointerRva - kTextRva));
  std::memcpy(std::span(other.file).subspan(kRelocOffset + kEntries).data(), &entry, sizeof(entry));
  memory = other.Loaded(kLoadedBase);
  std::fill_n(memory.begin() + kPointerRva, sizeof(std::uint64_t), kWritten);
  EXPECT_EQ(other.Compare(memory, kLoadedBase), std::nullopt) << "another relocation type";
  MockImage thunks;
  thunks.headers.sections.at(0).name = {'f', 'o', 't', 'h', 'k'};
  memory = thunks.Loaded(kLoadedBase);
  memory.at(kTextRva) ^= std::byte{1};
  EXPECT_EQ(thunks.Compare(memory, kLoadedBase), std::nullopt) << "function override thunks";
}

// Under the function override rule "fothk" is compared, and only the places the file's override
// entries name are left out, wherever they are.
TEST(CompareImageTest, TheFunctionOverrideRuleLeavesOutOnlyTheNamedPlaces) {
  constexpr std::uint32_t kConfigOffset = 0x400;
  constexpr std::uint32_t kConfigSize = 0x100;
  constexpr std::uint32_t kTableInSection = 0x10;
  constexpr std::uint16_t kRelocSection = 2;  // 1-based.
  constexpr std::size_t kTableFields = 0xE0;
  constexpr std::uint32_t kNamed = kTextRva + 0x40;
  constexpr std::uint16_t kRel32 = 0x1000;
  constexpr std::uint32_t kRel32Width = 4;
  MockImage image;
  image.headers.pe32_plus = true;
  image.headers.sections.at(0).name = {'f', 'o', 't', 'h', 'k'};
  image.headers.sections.at(1).raw_size = kConfigOffset + kConfigSize - kRelocOffset;
  image.headers.load_config = {.rva = kRelocRva + (kConfigOffset - kRelocOffset),
                               .size = kConfigSize};
  image.file.resize(kConfigOffset + kConfigSize);
  const std::vector<std::byte> table =
      pe::testing::BuildOverrideTable(kTextRva, {static_cast<std::uint16_t>(kRel32 | 0x40)});
  std::ranges::copy(table, image.file.begin() + kRelocOffset + kTableInSection);
  pe::testing::Put(image.file, kConfigOffset, kConfigSize);
  pe::testing::Put(image.file, kConfigOffset + kTableFields, kTableInSection);
  pe::testing::Put(image.file, kConfigOffset + kTableFields + 4, kRelocSection);
  const CompareOptions rule{.function_overrides_only = true};
  std::vector<std::byte> memory = image.Loaded(kLoadedBase);
  std::fill_n(memory.begin() + kNamed, kRel32Width, kWritten);
  EXPECT_EQ(image.Compare(memory, kLoadedBase, rule), std::nullopt) << "a named place";
  memory.at(kNamed + kRel32Width) ^= std::byte{1};
  EXPECT_EQ(image.Compare(memory, kLoadedBase, rule),
            (ImageDifference{.rva = kNamed + kRel32Width, .part = L"fothk"}))
      << "the byte after it";
  EXPECT_EQ(image.Compare(memory, kLoadedBase), std::nullopt) << "the rule off: fothk left out";
  image.headers.load_config = {};
  memory = image.Loaded(kLoadedBase);
  memory.at(kNamed) ^= std::byte{1};
  EXPECT_EQ(image.Compare(memory, kLoadedBase, rule),
            (ImageDifference{.rva = kNamed, .part = L"fothk"}))
      << "no load configuration: nothing named";
}

TEST(CompareImageTest, APatchedByteIsFound) {
  const MockImage image;
  std::vector<std::byte> memory = image.Loaded(kLoadedBase);
  constexpr std::uint32_t kPatched = kTextRva + 0x50;
  memory.at(kPatched) ^= std::byte{1};
  EXPECT_EQ(image.Compare(memory, kLoadedBase),
            (ImageDifference{.rva = kPatched, .part = L".text"}));
  memory = image.Loaded(kLoadedBase);
  constexpr std::uint32_t kHeaderByte = 0x40;
  memory.at(kHeaderByte) ^= std::byte{1};
  EXPECT_EQ(image.Compare(memory, kLoadedBase),
            (ImageDifference{.rva = kHeaderByte, .part = L"headers"}));
  const ImageDifference unrelocated = image.Compare(image.Loaded(kFileBase), kLoadedBase)
                                          .value_or(std::nullopt)
                                          .value_or(ImageDifference{});
  EXPECT_EQ(unrelocated.part, L".text") << "a pointer not relocated";
  EXPECT_GE(unrelocated.rva.value_or(0), kPointerRva);
  EXPECT_LT(unrelocated.rva.value_or(0), kPointerRva + sizeof(std::uint64_t));
}

// The headers come first and need no relocation. A file without relocations cannot be at another
// base; one without a relocation directory is compared as it is.
TEST(CompareImageTest, AnImageAtABaseItsFileCannotHaveIsFound) {
  MockImage image;
  std::vector<std::byte> memory = image.Loaded(kLoadedBase);
  memory.at(0) ^= std::byte{1};
  image.headers.base_relocations = {};
  EXPECT_EQ(image.Compare(memory, kLoadedBase), (ImageDifference{.rva = 0, .part = L"headers"}))
      << "before any relocation";
  image.headers.characteristics = pe::kRelocsStripped;
  const ImageDifference stripped = image.Compare(image.Loaded(kLoadedBase), kLoadedBase)
                                       .value_or(std::nullopt)
                                       .value_or(ImageDifference{.rva = 0, .part = {}});
  EXPECT_FALSE(stripped.rva);
  EXPECT_TRUE(stripped.part.contains(L"no relocations")) << stripped.part;
  image.headers.characteristics = 0;
  EXPECT_TRUE(image.Compare(image.Loaded(kLoadedBase), kLoadedBase).value_or(std::nullopt))
      << "no relocation directory: the relocated pointer differs";
  image.headers.sections.at(1).raw_size = kFileSize;  // A relocation directory past the file.
  image.headers.base_relocations = {.rva = kRelocRva, .size = kFileSize};
  memory = image.Loaded(kLoadedBase);
  memory.at(0) ^= std::byte{1};
  EXPECT_EQ(image.Compare(memory, kLoadedBase), (ImageDifference{.rva = 0, .part = L"headers"}))
      << "the headers before the relocation directory is read";
}

// Memory that cannot be read is a difference inside a mapping of the file still there, with the
// region's protection. The base the PEB names, and a process that has exited, give an error: not
// compared.
TEST(CompareImageTest, MemoryThatCannotBeReadDiffersInAMappingOfTheFile) {
  constexpr std::uint32_t kGuardedReadOnly = 0x102;  // PAGE_GUARD | PAGE_READONLY
  const MockImage image;
  std::vector<std::byte> short_memory = image.Loaded(kFileBase);
  short_memory.resize(kTextRva + 1);
  const Result<std::optional<ImageDifference>> found = image.Compare(short_memory, kFileBase);
  EXPECT_EQ(found.value_or(std::nullopt),
            (ImageDifference{.rva = kTextRva, .part = L".text", .unreadable = true}));
  bool exited = false;
  std::optional<std::uint32_t> asked;
  ImageMemory memory{.base = kFileBase,
                     .read = {},
                     .mapped = true,
                     .exited = [&exited] { return exited; },
                     .region = [&asked](std::uint32_t rva) -> Result<native::MemoryRegion> {
                       asked = rva;
                       return native::MemoryRegion{.allocation_base = kFileBase,
                                                   .image = true,
                                                   .protection = kGuardedReadOnly};
                     }};
  EXPECT_EQ(DescribeDifference(found, memory).value_or(std::nullopt),
            L".text at RVA 0x1000 cannot be read (protection 0x102)");
  EXPECT_EQ(asked, kTextRva);
  exited = true;
  EXPECT_FALSE(DescribeDifference(found, memory)) << "the process has exited";
  exited = false;
  memory.mapped = false;
  const Result<std::optional<std::wstring>> unmapped = DescribeDifference(found, memory);
  ASSERT_FALSE(unmapped) << "the base the PEB names";
  EXPECT_EQ(unmapped.error().code(), kErrorPartialCopy);
  const ImageDifference patched{.rva = kTextRva, .part = L".text"};
  EXPECT_EQ(DescribeDifference(patched, memory).value_or(std::nullopt), L".text at RVA 0x1000")
      << "a difference read from memory";
}

// A read given up or not made says nothing about the memory: an error, not a difference.
TEST(CompareImageTest, AReadGivenUpFailsTheComparison) {
  constexpr std::uint32_t kErrorTimeout = 1460;
  constexpr std::uint32_t kErrorNoSystemResources = 1450;
  const MockImage image;
  for (const std::uint32_t code : {kErrorTimeout, kErrorNoSystemResources}) {
    FileRelocations relocated;
    const Result<std::optional<ImageDifference>> found = CompareImage(
        image.headers, image.file.size(),
        [&image](pe::FileRange range) -> Result<std::vector<std::byte>> {
          const auto begin = image.file.begin() + static_cast<std::ptrdiff_t>(range.offset);
          return std::vector<std::byte>(begin, begin + static_cast<std::ptrdiff_t>(range.size));
        },
        relocated,
        [code](std::uint32_t /*rva*/, std::uint32_t /*size*/) -> Result<std::vector<std::byte>> {
          return std::unexpected(Error::Win32(code, L"mock read"));
        },
        kFileBase, {});
    ASSERT_FALSE(found);
    EXPECT_EQ(found.error().code(), code);
  }
}

// A stop ends the comparison inside a section, before the next part of 1 MiB is read.
TEST(CompareImageTest, AStopEndsTheComparisonInsideASection) {
  constexpr std::uint32_t kErrorCancelled = 1223;
  constexpr std::uint32_t kPart = std::uint32_t{1} << 20U;
  constexpr std::uint32_t kLargeText = 8 * kPart;
  MockImage image;
  image.headers.sections.at(0).virtual_size = kLargeText;
  image.headers.sections.at(0).raw_size = kLargeText;
  image.file.resize(kTextOffset + kLargeText);
  std::stop_source stop;
  std::uint32_t text_read = 0;
  FileRelocations relocated;
  const auto part = [&image](std::uint64_t offset, std::uint64_t size) {
    const auto begin = image.file.begin() + static_cast<std::ptrdiff_t>(offset);
    return std::vector<std::byte>(begin, begin + static_cast<std::ptrdiff_t>(size));
  };
  const Result<std::optional<ImageDifference>> found = CompareImage(
      image.headers, image.file.size(),
      [&part](pe::FileRange range) -> Result<std::vector<std::byte>> {
        return part(range.offset, range.size);
      },
      relocated,
      [&](std::uint32_t rva, std::uint32_t size) -> Result<std::vector<std::byte>> {
        if (rva < kTextRva) {
          return part(rva, size);
        }
        text_read += size;
        stop.request_stop();
        return part(kTextOffset + (rva - kTextRva), size);
      },
      kFileBase, stop.get_token());
  ASSERT_FALSE(found);
  EXPECT_EQ(found.error().code(), kErrorCancelled);
  EXPECT_EQ(text_read, kPart);
}

// A mapping gone by the time its read failed is not compared: no image region of its base at the
// RVA, or a region query that fails.
TEST(CompareImageTest, AMappingUnmappedBeforeItsReadIsNotCompared) {
  constexpr std::uint32_t kErrorAccessDenied = 5;
  const ImageDifference unreadable{.rva = kTextRva, .part = L".text", .unreadable = true};
  for (const Result<native::MemoryRegion>& region :
       {Result<native::MemoryRegion>(native::MemoryRegion{}),
        Result<native::MemoryRegion>(
            native::MemoryRegion{.allocation_base = kLoadedBase, .image = true}),
        Result<native::MemoryRegion>(native::MemoryRegion{.allocation_base = kFileBase})}) {
    const ImageMemory memory{.base = kFileBase,
                             .read = {},
                             .region = [&region](std::uint32_t /*rva*/) { return region; }};
    const Result<std::optional<std::wstring>> described = DescribeDifference(unreadable, memory);
    ASSERT_FALSE(described) << region->allocation_base;
    EXPECT_EQ(described.error().code(), kErrorMappingUnmapped);
    EXPECT_NE(described.error().ToString().find(L"the mapping was unmapped"), std::wstring::npos);
  }
  const ImageMemory failing{
      .base = kFileBase,
      .read = {},
      .region = [](std::uint32_t /*rva*/) -> Result<native::MemoryRegion> {
        return std::unexpected(Error::Win32(kErrorAccessDenied, L"mock query"));
      }};
  const Result<std::optional<std::wstring>> described = DescribeDifference(unreadable, failing);
  ASSERT_FALSE(described);
  EXPECT_EQ(described.error().code(), kErrorAccessDenied);
}

constexpr std::uint64_t kMagic = kImageBaseField - 28;  // The optional header's Magic.

// An IL-only PE32 image: the COM descriptor's flags over the relocation block, which stays
// readable.
[[nodiscard]] MockImage IlOnlyImage() {
  constexpr std::uint32_t kCorRva = kRelocRva + 4;
  constexpr std::uint32_t kCorOffset = kRelocOffset + 4;
  constexpr std::uint64_t kCorFlags = 16;
  constexpr std::uint32_t kCorSize = 0x48;
  constexpr std::uint32_t kIlOnly = 1;
  MockImage image;
  image.headers.sections.at(1).raw_size = kFileSize - kRelocOffset;
  image.headers.sections.at(1).virtual_size = kFileSize - kRelocOffset;
  image.headers.com_descriptor = {.rva = kCorRva, .size = kCorSize};
  std::memcpy(std::span(image.file).subspan(kCorOffset + kCorFlags).data(), &kIlOnly,
              sizeof(kIlOnly));
  return image;
}

// `memory` with the Magic the loader writes into a rewritten optional header.
[[nodiscard]] std::vector<std::byte> AsPe32Plus(std::vector<std::byte> memory) {
  constexpr std::uint16_t kPe32Plus = 0x20B;
  std::memcpy(std::span(memory).subspan(kMagic).data(), &kPe32Plus, sizeof(kPe32Plus));
  return memory;
}

// An IL-only PE32 image that a 64-bit process runs has its optional header made PE32+ by the
// loader: compared only with the rule on, and then without its headers.
TEST(CompareImageTest, AnIlOnlyImageRunAs64BitSkipsItsHeadersUnderTheRule) {
  const MockImage image = IlOnlyImage();
  const std::vector<std::byte> memory = AsPe32Plus(image.Loaded(kFileBase));
  EXPECT_EQ(image.Compare(memory, kFileBase, {.il_only_as_loaded = true}), std::nullopt);
  EXPECT_EQ(image.Compare(memory, kFileBase),
            (ImageDifference{.rva = static_cast<std::uint32_t>(kMagic), .part = L"headers"}))
      << "the rule off";
}

// The loader applies no base relocation to such an image at a moved base: under the rule its code
// is compared unrelocated. An image whose Magic in memory stays PE32 is relocated as before.
TEST(CompareImageTest, AnIlOnlyImageRunAs64BitIsNotRelocatedUnderTheRule) {
  const MockImage image = IlOnlyImage();
  const std::vector<std::byte> unrelocated = image.Loaded(kFileBase);
  EXPECT_EQ(image.Compare(AsPe32Plus(unrelocated), kLoadedBase, {.il_only_as_loaded = true}),
            std::nullopt);
  const ImageDifference pe32 = image.Compare(unrelocated, kLoadedBase, {.il_only_as_loaded = true})
                                   .value_or(std::nullopt)
                                   .value_or(ImageDifference{});
  EXPECT_EQ(pe32.part, L".text") << "the pointer not relocated";
  EXPECT_EQ(
      image.Compare(AsPe32Plus(image.Loaded(kLoadedBase)), kLoadedBase, {.il_only_as_loaded = true})
          .value_or(std::nullopt)
          .value_or(ImageDifference{})
          .part,
      L".text")
      << "relocated in memory, which the loader does not do";
}

// Nor does it bind imports: under the rule such an image's import address table is compared, and a
// file without relocations at a moved base is compared unrelocated.
TEST(CompareImageTest, AnIlOnlyImageRunAs64BitKeepsItsImportsUnderTheRule) {
  MockImage image = IlOnlyImage();
  std::vector<std::byte> bound = image.Loaded(kFileBase);
  std::fill_n(bound.begin() + kIatRva, kIatSize, kWritten);
  EXPECT_EQ(image.Compare(AsPe32Plus(bound), kFileBase, {.il_only_as_loaded = true}),
            (ImageDifference{.rva = kIatRva, .part = L".text"}));
  EXPECT_EQ(image.Compare(bound, kFileBase, {.il_only_as_loaded = true}), std::nullopt)
      << "Magic PE32 in memory: the table is left out";
  image.headers.characteristics = pe::kRelocsStripped;
  EXPECT_EQ(
      image.Compare(AsPe32Plus(image.Loaded(kFileBase)), kLoadedBase, {.il_only_as_loaded = true}),
      std::nullopt);
  EXPECT_TRUE(image.Compare(image.Loaded(kFileBase), kLoadedBase, {.il_only_as_loaded = true})
                  .value_or(std::nullopt))
      << "Magic PE32 in memory: no relocations is a difference";
}

}  // namespace
}  // namespace qi::enrich::detail
