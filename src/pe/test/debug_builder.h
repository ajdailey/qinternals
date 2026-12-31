// Mock CodeView records and MSF 7.00 PDB files for the debug_info tests and the pe_headers and
// pdb_info seed corpora (PeCorpusTest checks each committed seed against AllHeaderSeeds and
// PdbSeeds).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "pe_builder.h"
#include "qi/pe/debug_info.h"
#include "qi/pe/pe_image.h"

namespace qi::pe::testing {

inline constexpr PdbGuid kMockPdbGuid{
    std::byte{0x10}, std::byte{0x32}, std::byte{0x54}, std::byte{0x76},
    std::byte{0x98}, std::byte{0xBA}, std::byte{0xDC}, std::byte{0xFE},
    std::byte{0x01}, std::byte{0x23}, std::byte{0x45}, std::byte{0x67},
    std::byte{0x89}, std::byte{0xAB}, std::byte{0xCD}, std::byte{0xEF}};
inline constexpr std::uint32_t kMockPdbAge = 3;

namespace pdb_layout {
inline constexpr std::string_view kMagic(
    "Microsoft C/C++ MSF 7.00\r\n\x1a"
    "DS\0\0\0",
    32);
inline constexpr std::size_t kBlockSizeField = 32;
inline constexpr std::size_t kFreeMapField = 36;
inline constexpr std::size_t kNumBlocksField = 40;
inline constexpr std::size_t kDirectoryBytesField = 44;
inline constexpr std::size_t kBlockMapField = 52;
// Blocks: 0 superblock, 1 and 2 free block maps, 3 block map, 4 directory, 5 info, 6 DBI.
inline constexpr std::uint32_t kBlockMapBlock = 3;
inline constexpr std::uint32_t kDirectoryBlock = 4;
inline constexpr std::uint32_t kInfoBlock = 5;
inline constexpr std::uint32_t kDbiBlock = 6;
inline constexpr std::uint32_t kBlockCount = 7;
inline constexpr std::uint32_t kInfoVersion = 20000404;  // VC70
inline constexpr std::uint32_t kInfoSize = 28;
inline constexpr std::uint32_t kDbiSize = 64;
inline constexpr std::uint32_t kDbiVersionHeader = 19990903;  // V70
inline constexpr std::uint32_t kNil = 0xFFFFFFFF;
inline constexpr std::uint32_t kSignatureStamp = 0x5F000000;  // The info stream's time stamp.
inline constexpr std::size_t kInfoAge = 8;
inline constexpr std::size_t kInfoGuid = 12;
inline constexpr std::size_t kDbiAge = 8;
inline constexpr std::size_t kInfoSizeEntry = 8;  // In the directory.
inline constexpr std::uint32_t kSeedBlockSize = 512;
inline constexpr std::uint32_t kBadBlockSize = 300;
inline constexpr std::uint32_t kShortInfoSize = 27;
}  // namespace pdb_layout

namespace debug_layout {
inline constexpr std::uint32_t kRsdsSignature = 0x53445352;  // "RSDS"
inline constexpr std::size_t kEntryType = 12;
inline constexpr std::size_t kEntrySizeOfData = 16;
inline constexpr std::size_t kEntryPointerToRawData = 24;
}  // namespace debug_layout

struct PdbSpec {
  std::uint32_t block_size = pdb_layout::kSeedBlockSize;
  PdbGuid guid = kMockPdbGuid;
  std::uint32_t info_age = kMockPdbAge;
  std::uint32_t dbi_age = kMockPdbAge;
  bool dbi = true;  // Stream 3 present.
};

// A PDB of four streams: 0 empty, 1 the info stream, 2 nil, 3 the DBI stream (or nil).
inline Bytes BuildPdb(const PdbSpec& spec) {
  namespace l = pdb_layout;
  const std::uint32_t bs = spec.block_size;
  Bytes bytes(std::size_t{l::kBlockCount} * bs);
  std::memcpy(bytes.data(), l::kMagic.data(), l::kMagic.size());
  Put(bytes, l::kBlockSizeField, bs);
  Put(bytes, l::kFreeMapField, std::uint32_t{1});
  Put(bytes, l::kNumBlocksField, l::kBlockCount);
  const std::vector<std::uint32_t> directory = {
      4, 0, l::kInfoSize, l::kNil, spec.dbi ? l::kDbiSize : l::kNil, l::kInfoBlock};
  std::vector<std::uint32_t> words = directory;
  if (spec.dbi) {
    words.push_back(l::kDbiBlock);
  }
  Put(bytes, l::kDirectoryBytesField, static_cast<std::uint32_t>(words.size() * 4));
  Put(bytes, l::kBlockMapField, l::kBlockMapBlock);
  Put(bytes, std::size_t{l::kBlockMapBlock} * bs, l::kDirectoryBlock);
  for (std::size_t i = 0; i < words.size(); ++i) {
    Put(bytes, (std::size_t{l::kDirectoryBlock} * bs) + (i * 4), words.at(i));
  }
  const std::size_t info = std::size_t{l::kInfoBlock} * bs;
  Put(bytes, info, l::kInfoVersion);
  Put(bytes, info + 4, l::kSignatureStamp);
  Put(bytes, info + l::kInfoAge, spec.info_age);
  std::memcpy(&bytes.at(info + l::kInfoGuid), spec.guid.data(), spec.guid.size());
  if (spec.dbi) {
    const std::size_t dbi = std::size_t{l::kDbiBlock} * bs;
    Put(bytes, dbi, l::kNil);  // VersionSignature -1.
    Put(bytes, dbi + 4, l::kDbiVersionHeader);
    Put(bytes, dbi + l::kDbiAge, spec.dbi_age);
  }
  return bytes;
}

// An RSDS record naming `path`.
inline Bytes RsdsRecord(const PdbGuid& guid, std::uint32_t age, std::string_view path) {
  Bytes record;
  Put(record, 0, debug_layout::kRsdsSignature);
  record.resize(4 + guid.size());
  std::memcpy(&record.at(4), guid.data(), guid.size());
  Put(record, record.size(), age);
  for (const char c : path) {
    record.push_back(static_cast<std::byte>(c));
  }
  record.push_back(std::byte{0});
  return record;
}

// A file whose one section maps RVA 0x1000 to file offset 0x200 (0x200 bytes), its debug directory
// at the section's start, and the CodeView records the entries point at from file offset 0x400.
struct DebugImage {
  Bytes file;
  ImageHeaders headers;
};

struct DebugEntry {
  std::uint32_t type = 2;  // IMAGE_DEBUG_TYPE_CODEVIEW
  Bytes record;
};

inline constexpr std::uint32_t kDebugSectionRva = 0x1000;
inline constexpr std::uint32_t kDebugSectionOffset = 0x200;
inline constexpr std::uint32_t kDebugSectionSize = 0x200;
inline constexpr std::uint32_t kRecordsOffset = 0x400;
inline constexpr std::size_t kDebugEntrySize = 28;

inline DebugImage BuildDebugImage(const std::vector<DebugEntry>& entries) {
  DebugImage image;
  image.file.resize(kRecordsOffset);
  image.headers.sections.push_back(Section{.name = {},
                                           .virtual_address = kDebugSectionRva,
                                           .virtual_size = kDebugSectionSize,
                                           .raw_offset = kDebugSectionOffset,
                                           .raw_size = kDebugSectionSize,
                                           .characteristics = 0});
  image.headers.debug_directory = {
      .rva = kDebugSectionRva,
      .size = static_cast<std::uint32_t>(entries.size() * kDebugEntrySize)};
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const std::size_t entry = kDebugSectionOffset + (i * kDebugEntrySize);
    const auto offset = static_cast<std::uint32_t>(image.file.size());
    Put(image.file, entry + debug_layout::kEntryType, entries.at(i).type);
    Put(image.file, entry + debug_layout::kEntrySizeOfData,
        static_cast<std::uint32_t>(entries.at(i).record.size()));
    Put(image.file, entry + debug_layout::kEntryPointerToRawData, offset);
    image.file.insert(image.file.end(), entries.at(i).record.begin(), entries.at(i).record.end());
  }
  return image;
}

// Where the two images below hold what they add: past the export names, inside the file data of the
// first section.
inline constexpr std::uint32_t kAddedAt = 0x80;

// Points the data directory at `directory` to `size` bytes at kAddedAt.
inline void PutDirectory(Bytes& image, std::size_t directory, std::uint32_t size) {
  Put(image, directory, layout::kRdataRva + kAddedAt);
  Put(image, directory + sizeof(std::uint32_t), size);
}

// MockImageSpec with one debug directory entry and the RSDS record of mock.pdb after it.
inline Bytes BuildImageWithRecord() {
  ImageOffsets offsets;
  Bytes image = BuildImage(MockImageSpec(), &offsets);
  const std::size_t entry = offsets.export_directory + kAddedAt;
  const std::size_t at = entry + kDebugEntrySize;
  const Bytes record = RsdsRecord(kMockPdbGuid, kMockPdbAge, "C:\\mock\\mock.pdb");
  PutDirectory(image, offsets.debug, static_cast<std::uint32_t>(kDebugEntrySize));
  Put(image, entry + debug_layout::kEntryType, DebugEntry{}.type);
  Put(image, entry + debug_layout::kEntrySizeOfData, static_cast<std::uint32_t>(record.size()));
  Put(image, entry + debug_layout::kEntryPointerToRawData, static_cast<std::uint32_t>(at));
  std::memcpy(&image.at(at), record.data(), record.size());
  return image;
}

// MockImageSpec with a load configuration that names the function override table after it.
inline Bytes BuildImageWithOverrides() {
  constexpr std::size_t kTableOffsetField =
      0xE0;  // DynamicValueRelocTableOffset, then the section.
  constexpr std::uint32_t kConfigSize = 0xE8;
  constexpr std::uint32_t kPage = 0x1000;
  constexpr std::uint16_t kRel32At40 = 0x1040;
  constexpr std::uint16_t kBranch26At80 = 0x2080;
  ImageOffsets offsets;
  Bytes image = BuildImage(MockImageSpec(), &offsets);
  const std::size_t config = offsets.export_directory + kAddedAt;
  const Bytes table = BuildOverrideTable(kPage, {kRel32At40, kBranch26At80});
  PutDirectory(image, offsets.load_config, kConfigSize);
  Put(image, config, kConfigSize);
  Put(image, config + kTableOffsetField, kAddedAt + kConfigSize);  // In the first section.
  Put(image, config + kTableOffsetField + sizeof(std::uint32_t), std::uint16_t{1});
  std::memcpy(&image.at(config + kConfigSize), table.data(), table.size());
  return image;
}

// The pe_headers seeds: HeaderSeeds and the images above.
inline std::vector<Seed> AllHeaderSeeds() {
  std::vector<Seed> seeds = HeaderSeeds();
  seeds.push_back({.file = "rsds_record.bin", .bytes = BuildImageWithRecord()});
  seeds.push_back({.file = "function_overrides.bin", .bytes = BuildImageWithOverrides()});
  return seeds;
}

// The pdb_info seeds: PDB files, valid and malformed.
inline std::vector<Seed> PdbSeeds() {
  namespace l = pdb_layout;
  std::vector<Seed> seeds;
  seeds.push_back({.file = "valid.bin", .bytes = BuildPdb({})});
  seeds.push_back({.file = "no_dbi.bin", .bytes = BuildPdb({.dbi = false})});
  Bytes magic = BuildPdb({});
  magic.at(0) = std::byte{'m'};
  seeds.push_back({.file = "wrong_magic.bin", .bytes = magic});
  Bytes block_size = BuildPdb({});
  Put(block_size, l::kBlockSizeField, l::kBadBlockSize);
  seeds.push_back({.file = "bad_block_size.bin", .bytes = block_size});
  Bytes past_end = BuildPdb({});
  Put(past_end, l::kBlockMapField, l::kBlockCount);
  seeds.push_back({.file = "block_past_end.bin", .bytes = past_end});
  Bytes streams = BuildPdb({});
  Put(streams, std::size_t{l::kDirectoryBlock} * l::kSeedBlockSize, layout::kHugeCount32);
  seeds.push_back({.file = "huge_stream_count.bin", .bytes = streams});
  Bytes truncated = BuildPdb({});
  truncated.resize(std::size_t{l::kInfoBlock} * l::kSeedBlockSize);
  seeds.push_back({.file = "truncated.bin", .bytes = truncated});
  Bytes short_info = BuildPdb({});
  Put(short_info, (std::size_t{l::kDirectoryBlock} * l::kSeedBlockSize) + l::kInfoSizeEntry,
      l::kShortInfoSize);
  seeds.push_back({.file = "short_info.bin", .bytes = short_info});
  return seeds;
}

}  // namespace qi::pe::testing
