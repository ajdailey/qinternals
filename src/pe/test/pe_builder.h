#pragma once

// Builds small PE images and version resources in memory for the pe tests and the fuzz seed
// corpora (PeCorpusTest checks each committed seed against AllHeaderSeeds, in debug_builder.h, and
// VersionSeeds). Text is ASCII, one UTF-16 unit per character.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace qi::pe::testing {

using Bytes = std::vector<std::byte>;

// PE layout values the builder writes.
namespace layout {
inline constexpr std::size_t kLfanew = 0x40;
inline constexpr std::size_t kLfanewField = 0x3C;
inline constexpr std::size_t kSignatureSize = 4;
inline constexpr std::size_t kFileHeaderSize = 20;
inline constexpr std::size_t kSectionsField = 2;
inline constexpr std::size_t kTimeStampField = 4;
inline constexpr std::size_t kOptionalSizeField = 16;
inline constexpr std::size_t kCharacteristicsField = 18;
inline constexpr std::size_t kPe32PlusOptionalSize = 240;
inline constexpr std::size_t kPe32OptionalSize = 224;
inline constexpr std::size_t kEntryPointField = 16;
inline constexpr std::size_t kPe32PlusImageBase = 24;
inline constexpr std::size_t kPe32ImageBase = 28;
inline constexpr std::size_t kSectionAlignmentField = 32;
inline constexpr std::size_t kFileAlignmentField = 36;
inline constexpr std::size_t kSizeOfImageField = 56;
inline constexpr std::size_t kSizeOfHeadersField = 60;
inline constexpr std::size_t kDllCharacteristicsField = 70;
inline constexpr std::size_t kPe32PlusDirectoryCount = 108;
inline constexpr std::size_t kPe32DirectoryCount = 92;
inline constexpr std::size_t kPe32PlusDirectories = 112;
inline constexpr std::size_t kPe32Directories = 96;
inline constexpr std::size_t kDirectorySize = 8;
inline constexpr std::size_t kResourceDirectory = 2;
inline constexpr std::size_t kCertificateDirectory = 4;
inline constexpr std::size_t kDebugDirectory = 6;
inline constexpr std::size_t kLoadConfigDirectory = 10;
inline constexpr std::uint32_t kDirectoryCount = 16;
inline constexpr std::size_t kSectionHeaderSize = 40;
inline constexpr std::size_t kSectionVirtualSize = 8;
inline constexpr std::size_t kSectionRva = 12;
inline constexpr std::size_t kSectionRawSize = 16;
inline constexpr std::size_t kSectionRawOffset = 20;
inline constexpr std::size_t kSectionCharacteristics = 36;
inline constexpr std::size_t kSectionCount = 2;
inline constexpr std::size_t kExportDirectorySize = 40;
inline constexpr std::size_t kExportNamesField = 24;
inline constexpr std::size_t kExportTableField = 32;
inline constexpr std::size_t kNameRvaSize = 4;
inline constexpr std::uint16_t kDosMagic = 0x5A4D;
inline constexpr std::uint32_t kPeSignature = 0x00004550;
inline constexpr std::uint16_t kPe32PlusMagic = 0x20B;
inline constexpr std::uint16_t kPe32Magic = 0x10B;
inline constexpr std::uint16_t kCharacteristics = 0x2022;  // Executable, large address aware, DLL.
inline constexpr std::uint32_t kFileAlignment = 0x200;
inline constexpr std::uint32_t kSectionAlignment = 0x1000;
inline constexpr std::uint32_t kRdataRva = 0x1000;
inline constexpr std::uint32_t kRsrcRva = 0x2000;
// Resource tree: root at 0, name level at 0x18, language level at 0x30, then a data entry and the
// resource bytes per language; with one language at 0x48 and 0x58. A directory has 16 header bytes,
// then an ID and an offset per entry.
inline constexpr std::size_t kIdEntriesField = 14;
inline constexpr std::size_t kEntryIdField = 16;
inline constexpr std::size_t kEntryOffsetField = 20;
inline constexpr std::size_t kNameLevel = 0x18;
inline constexpr std::size_t kLanguageLevel = 0x30;
inline constexpr std::size_t kDirectoryEntrySize = 8;
inline constexpr std::size_t kDataEntrySize = 16;
inline constexpr std::uint32_t kSubdirectory = 0x80000000U;
inline constexpr std::uint32_t kRtVersion = 16;
inline constexpr std::uint32_t kEnglishUs = 0x409;
// Version blocks.
inline constexpr std::size_t kBlockHeaderSize = 6;
inline constexpr std::size_t kValueLengthField = 2;
inline constexpr std::size_t kTypeField = 4;
inline constexpr std::size_t kAlignment = 4;
// Counts the malformed seeds and tests write.
inline constexpr std::uint16_t kHugeCount16 = 0xFFFF;
inline constexpr std::uint32_t kHugeCount32 = 0xFFFFFFFF;
}  // namespace layout

template <typename T>
void Put(Bytes& bytes, std::size_t offset, T value) {
  if (bytes.size() < offset + sizeof(T)) {
    bytes.resize(offset + sizeof(T));
  }
  std::memcpy(&bytes.at(offset), &value, sizeof(T));
}

inline void PadTo4(Bytes& bytes) {
  while (bytes.size() % layout::kAlignment != 0) {
    bytes.push_back(std::byte{0});
  }
}

inline void AppendUtf16(Bytes& bytes, const std::wstring& text) {
  for (const wchar_t c : text) {
    Put(bytes, bytes.size(), static_cast<std::uint16_t>(c));
  }
  Put(bytes, bytes.size(), std::uint16_t{0});
}

// One VS_VERSIONINFO block. wLength covers the header, key, value and children; the padding
// after the last child is not counted.
struct VersionBlock {
  std::wstring key;
  bool text = false;
  Bytes value;                                // A binary value.
  std::wstring text_value;                    // A text value, written with its NUL.
  std::optional<std::uint16_t> value_length;  // Overrides wValueLength.
  std::vector<VersionBlock> children;
};

inline Bytes Encode(const VersionBlock& block) {
  Bytes bytes(layout::kBlockHeaderSize);
  AppendUtf16(bytes, block.key);
  PadTo4(bytes);
  std::uint16_t value_length = 0;
  if (block.text) {
    AppendUtf16(bytes, block.text_value);
    value_length = static_cast<std::uint16_t>(block.text_value.size() + 1);
  } else {
    bytes.insert(bytes.end(), block.value.begin(), block.value.end());
    value_length = static_cast<std::uint16_t>(block.value.size());
  }
  for (const VersionBlock& child : block.children) {
    PadTo4(bytes);
    const Bytes encoded = Encode(child);
    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
  }
  Put(bytes, 0, static_cast<std::uint16_t>(bytes.size()));
  Put(bytes, layout::kValueLengthField, block.value_length.value_or(value_length));
  Put(bytes, layout::kTypeField, static_cast<std::uint16_t>(block.text ? 1 : 0));
  return bytes;
}

inline constexpr std::uint64_t kMockFileVersion = 0x0001000200030004ULL;     // 1.2.3.4
inline constexpr std::uint64_t kMockProductVersion = 0x0005000600070008ULL;  // 5.6.7.8
inline constexpr std::uint32_t kMockFileFlagsMask = 0x3F;
inline constexpr std::uint32_t kMockFileOs = 0x40004;  // VOS_NT_WINDOWS32
inline constexpr std::uint32_t kMockFileType = 1;      // VFT_APP

inline Bytes FixedFileInfoBytes() {
  constexpr unsigned kHighShift = 32;
  constexpr std::uint32_t kSignature = 0xFEEF04BD;
  constexpr std::uint32_t kStructVersion = 0x00010000;
  const std::array<std::uint32_t, 13> words = {
      kSignature,
      kStructVersion,
      static_cast<std::uint32_t>(kMockFileVersion >> kHighShift),
      static_cast<std::uint32_t>(kMockFileVersion),
      static_cast<std::uint32_t>(kMockProductVersion >> kHighShift),
      static_cast<std::uint32_t>(kMockProductVersion),
      kMockFileFlagsMask,
      0,
      kMockFileOs,
      kMockFileType,
      0,
      0,
      0};
  Bytes bytes;
  for (const std::uint32_t word : words) {
    Put(bytes, bytes.size(), word);
  }
  return bytes;
}

inline VersionBlock StringEntry(std::wstring key, std::wstring value) {
  return VersionBlock{.key = std::move(key),
                      .text = true,
                      .value = {},
                      .text_value = std::move(value),
                      .value_length = std::nullopt,
                      .children = {}};
}

inline VersionBlock Node(std::wstring key, std::vector<VersionBlock> children) {
  return VersionBlock{.key = std::move(key),
                      .text = false,
                      .value = {},
                      .text_value = {},
                      .value_length = std::nullopt,
                      .children = std::move(children)};
}

// The fixed info above, then English (0409, code page 04B0) and German (0407) string tables.
inline VersionBlock MockVersion() {
  VersionBlock root =
      Node(L"VS_VERSION_INFO",
           {Node(L"StringFileInfo",
                 {Node(L"040904B0", {StringEntry(L"CompanyName", L"Mock Company"),
                                     StringEntry(L"FileDescription", L"Mock tool"),
                                     StringEntry(L"FileVersion", L"1.2.3.4")}),
                  Node(L"040704B0", {StringEntry(L"FileDescription", L"Mock Werkzeug")})}),
            Node(L"VarFileInfo", {})});
  root.value = FixedFileInfoBytes();
  return root;
}

inline constexpr std::uint16_t kMachineX64 = 0x8664;
inline constexpr std::uint16_t kMachineX86 = 0x14C;
inline constexpr std::uint64_t kMockImageBase = 0x140000000ULL;
inline constexpr std::uint64_t kMockImageBase32 = 0x400000;
inline constexpr std::uint32_t kMockTimeStamp = 0x5F000000;
inline constexpr std::uint16_t kMockDllCharacteristics = 0x0160;  // Dynamic base, NX, high entropy.

struct VersionResource {
  std::uint32_t language = 0;  // The directory entry's name field.
  Bytes bytes;
};

struct ImageSpec {
  bool pe32_plus = true;
  std::uint16_t machine = kMachineX64;
  std::uint64_t image_base = kMockImageBase;
  std::uint32_t time_date_stamp = kMockTimeStamp;
  std::uint16_t dll_characteristics = kMockDllCharacteristics;
  std::vector<std::string> exports;
  std::optional<Bytes> version;  // Of language 0x409.
  // Further version resources with their languages, before that one.
  std::vector<VersionResource> others{};
};

// File offsets of the fields the tests patch.
struct ImageOffsets {
  std::size_t number_of_sections = 0;
  std::size_t entry_point = 0;
  std::size_t first_section = 0;
  std::size_t export_directory = 0;
  std::size_t resource_root = 0;
  std::size_t certificate_table = 0;  // The data directory.
  std::size_t debug = 0;              // As certificate_table,
  std::size_t load_config = 0;        // and this.
};

inline std::uint32_t AlignTo(std::size_t value, std::uint32_t alignment) {
  return static_cast<std::uint32_t>((value + alignment - 1) / alignment * alignment);
}

// .rdata: the export directory, the name RVA table, the names.
inline Bytes BuildRdata(const std::vector<std::string>& exports) {
  using namespace layout;
  Bytes rdata(kExportDirectorySize);
  const std::size_t table = rdata.size();
  rdata.resize(table + (exports.size() * kNameRvaSize));
  for (std::size_t i = 0; i < exports.size(); ++i) {
    Put(rdata, table + (i * kNameRvaSize), static_cast<std::uint32_t>(kRdataRva + rdata.size()));
    for (const char c : exports.at(i)) {
      rdata.push_back(static_cast<std::byte>(c));
    }
    rdata.push_back(std::byte{0});
  }
  Put(rdata, kExportNamesField, static_cast<std::uint32_t>(exports.size()));
  Put(rdata, kExportTableField, static_cast<std::uint32_t>(kRdataRva + table));
  return rdata;
}

// .rsrc: the type and name levels with one entry each, the language level, the data entries, the
// version resources in the order given.
inline Bytes BuildRsrc(const std::vector<VersionResource>& versions) {
  using namespace layout;
  Bytes rsrc;
  const auto entry = [&rsrc](std::size_t directory, std::size_t index, std::uint32_t id,
                             std::size_t offset) {
    Put(rsrc, directory + kIdEntriesField, static_cast<std::uint16_t>(index + 1));
    Put(rsrc, directory + kEntryIdField + (index * kDirectoryEntrySize), id);
    Put(rsrc, directory + kEntryOffsetField + (index * kDirectoryEntrySize),
        static_cast<std::uint32_t>(offset));
  };
  entry(0, 0, kRtVersion, kSubdirectory | kNameLevel);
  entry(kNameLevel, 0, 1, kSubdirectory | kLanguageLevel);
  const std::size_t data_entries =
      kLanguageLevel + kEntryIdField + (versions.size() * kDirectoryEntrySize);
  Bytes resources;
  const std::size_t start = data_entries + (versions.size() * kDataEntrySize);
  std::size_t index = 0;
  for (const auto& [language, version] : versions) {
    const std::size_t data = data_entries + (index * kDataEntrySize);
    entry(kLanguageLevel, index++, language, data);
    PadTo4(resources);
    Put(rsrc, data, static_cast<std::uint32_t>(kRsrcRva + start + resources.size()));
    Put(rsrc, data + sizeof(std::uint32_t), static_cast<std::uint32_t>(version.size()));
    resources.insert(resources.end(), version.begin(), version.end());
  }
  rsrc.resize(start);
  rsrc.insert(rsrc.end(), resources.begin(), resources.end());
  return rsrc;
}

// A DOS header, PE headers, .rdata and, with a version, .rsrc (type 16, name 1).
inline Bytes BuildImage(const ImageSpec& spec, ImageOffsets* offsets = nullptr) {
  using namespace layout;
  const std::size_t file_header = kLfanew + kSignatureSize;
  const std::size_t optional = file_header + kFileHeaderSize;
  const std::size_t optional_size = spec.pe32_plus ? kPe32PlusOptionalSize : kPe32OptionalSize;
  const std::size_t sections = optional + optional_size;
  const Bytes rdata = BuildRdata(spec.exports);
  std::vector<VersionResource> versions = spec.others;
  if (spec.version) {
    versions.push_back({.language = kEnglishUs, .bytes = *spec.version});
  }
  const Bytes rsrc = versions.empty() ? Bytes{} : BuildRsrc(versions);

  const std::uint32_t headers_size =
      AlignTo(sections + (kSectionCount * kSectionHeaderSize), kFileAlignment);
  const std::uint32_t rdata_raw = headers_size;
  const std::uint32_t rdata_size = AlignTo(rdata.size(), kFileAlignment);
  const std::uint32_t rsrc_raw = rdata_raw + rdata_size;
  const std::uint32_t rsrc_size = AlignTo(rsrc.size(), kFileAlignment);
  Bytes image(std::size_t{rsrc_raw} + rsrc_size);

  Put(image, 0, kDosMagic);
  Put(image, kLfanewField, static_cast<std::uint32_t>(kLfanew));
  Put(image, kLfanew, kPeSignature);
  Put(image, file_header, spec.machine);
  Put(image, file_header + kSectionsField, static_cast<std::uint16_t>(kSectionCount));
  Put(image, file_header + kTimeStampField, spec.time_date_stamp);
  Put(image, file_header + kOptionalSizeField, static_cast<std::uint16_t>(optional_size));
  Put(image, file_header + kCharacteristicsField, kCharacteristics);

  Put(image, optional, spec.pe32_plus ? kPe32PlusMagic : kPe32Magic);
  if (spec.pe32_plus) {
    Put(image, optional + kPe32PlusImageBase, spec.image_base);
  } else {
    Put(image, optional + kPe32ImageBase, static_cast<std::uint32_t>(spec.image_base));
  }
  Put(image, optional + kSectionAlignmentField, kSectionAlignment);
  Put(image, optional + kFileAlignmentField, kFileAlignment);
  Put(image, optional + kSizeOfImageField, AlignTo(kRsrcRva + rsrc.size(), kSectionAlignment));
  Put(image, optional + kSizeOfHeadersField, headers_size);
  Put(image, optional + kDllCharacteristicsField, spec.dll_characteristics);
  Put(image, optional + (spec.pe32_plus ? kPe32PlusDirectoryCount : kPe32DirectoryCount),
      kDirectoryCount);
  const std::size_t directories =
      optional + (spec.pe32_plus ? kPe32PlusDirectories : kPe32Directories);
  Put(image, directories, kRdataRva);
  Put(image, directories + sizeof(std::uint32_t), static_cast<std::uint32_t>(kExportDirectorySize));
  if (!versions.empty()) {
    const std::size_t resource = directories + (kResourceDirectory * kDirectorySize);
    Put(image, resource, kRsrcRva);
    Put(image, resource + sizeof(std::uint32_t), static_cast<std::uint32_t>(rsrc.size()));
  }

  const auto section = [&image, sections](std::size_t index, const std::string& name,
                                          std::uint32_t rva, std::size_t virtual_size,
                                          std::uint32_t raw, std::uint32_t raw_size) {
    const std::size_t at = sections + (index * kSectionHeaderSize);
    std::memcpy(&image.at(at), name.data(), name.size());
    Put(image, at + kSectionVirtualSize, static_cast<std::uint32_t>(virtual_size));
    Put(image, at + kSectionRva, rva);
    Put(image, at + kSectionRawSize, raw_size);
    Put(image, at + kSectionRawOffset, raw);
  };
  section(0, ".rdata", kRdataRva, rdata.size(), rdata_raw, rdata_size);
  section(1, ".rsrc", kRsrcRva, rsrc.size(), rsrc_raw, rsrc_size);
  std::memcpy(&image.at(rdata_raw), rdata.data(), rdata.size());
  if (!rsrc.empty()) {
    std::memcpy(&image.at(rsrc_raw), rsrc.data(), rsrc.size());
  }
  if (offsets != nullptr) {
    *offsets =
        ImageOffsets{.number_of_sections = file_header + kSectionsField,
                     .entry_point = optional + kEntryPointField,
                     .first_section = sections,
                     .export_directory = rdata_raw,
                     .resource_root = rsrc_raw,
                     .certificate_table = directories + (kCertificateDirectory * kDirectorySize),
                     .debug = directories + (kDebugDirectory * kDirectorySize),
                     .load_config = directories + (kLoadConfigDirectory * kDirectorySize)};
  }
  return image;
}

inline ImageSpec MockImageSpec() {
  return ImageSpec{.pe32_plus = true,
                   .machine = kMachineX64,
                   .image_base = kMockImageBase,
                   .time_date_stamp = kMockTimeStamp,
                   .dll_characteristics = kMockDllCharacteristics,
                   .exports = {"MockAlpha", "MockBeta", "MockGamma"},
                   .version = Encode(MockVersion())};
}

struct Seed {
  std::string file;
  Bytes bytes;
};

// MockImageSpec with its first section writable and executable and the entry point in it.
inline Bytes BuildPackedImage() {
  constexpr std::uint32_t kWritableCode = 0xE0000020;  // Code, executable, readable, writable.
  ImageOffsets offsets;
  Bytes image = BuildImage(MockImageSpec(), &offsets);
  Put(image, offsets.entry_point, layout::kRdataRva);
  Put(image, offsets.first_section + layout::kSectionCharacteristics, kWritableCode);
  return image;
}

inline constexpr std::size_t kTruncatedImage = 0x100;

// The pe_headers seeds that need no more than BuildImage: whole images, valid and malformed.
inline std::vector<Seed> HeaderSeeds() {
  std::vector<Seed> seeds;
  seeds.push_back({.file = "pe32plus.bin", .bytes = BuildImage(MockImageSpec())});
  ImageSpec pe32 = MockImageSpec();
  pe32.pe32_plus = false;
  pe32.machine = kMachineX86;
  pe32.image_base = kMockImageBase32;
  seeds.push_back({.file = "pe32.bin", .bytes = BuildImage(pe32)});
  ImageSpec bare = MockImageSpec();
  bare.exports.clear();
  bare.version.reset();
  seeds.push_back({.file = "no_version.bin", .bytes = BuildImage(bare)});
  Bytes truncated = BuildImage(MockImageSpec());
  truncated.resize(kTruncatedImage);
  seeds.push_back({.file = "truncated.bin", .bytes = truncated});
  ImageOffsets offsets;
  Bytes sections = BuildImage(MockImageSpec(), &offsets);
  Put(sections, offsets.number_of_sections, layout::kHugeCount16);
  seeds.push_back({.file = "huge_sections.bin", .bytes = sections});
  Bytes names = BuildImage(MockImageSpec(), &offsets);
  Put(names, offsets.export_directory + layout::kExportNamesField, layout::kHugeCount32);
  seeds.push_back({.file = "huge_names.bin", .bytes = names});
  seeds.push_back({.file = "packed.bin", .bytes = BuildPackedImage()});
  return seeds;
}

// The pe_version seeds: version resources, valid and malformed.
inline std::vector<Seed> VersionSeeds() {
  std::vector<Seed> seeds;
  seeds.push_back({.file = "two_languages.bin", .bytes = Encode(MockVersion())});
  VersionBlock in_bytes = MockVersion();
  // wValueLength in bytes, not characters, as some resource compilers write it.
  VersionBlock& entry = in_bytes.children.at(0).children.at(0).children.at(0);
  entry.value_length = static_cast<std::uint16_t>((entry.text_value.size() + 1) * 2);
  seeds.push_back({.file = "value_in_bytes.bin", .bytes = Encode(in_bytes)});
  Bytes past_parent = Encode(MockVersion());
  Put(past_parent, 0, static_cast<std::uint16_t>(past_parent.size() + 2));
  seeds.push_back({.file = "past_parent.bin", .bytes = past_parent});
  VersionBlock wrong_root = MockVersion();
  wrong_root.key = L"VS_MOCK_INFO";
  seeds.push_back({.file = "wrong_root.bin", .bytes = Encode(wrong_root)});
  VersionBlock bad_key = MockVersion();
  bad_key.children.at(0).children.at(1).key = L"0407XXB0";
  seeds.push_back({.file = "bad_table_key.bin", .bytes = Encode(bad_key)});
  return seeds;
}

// A version 1 dynamic value relocation table with one function override entry: one override
// whose relocation block, at `page`, holds `entries` (type << 12 | offset), padded to 4 bytes.
// `symbol_bytes` is 8 for PE32+, 4 for PE32.
inline Bytes BuildOverrideTable(std::uint32_t page, const std::vector<std::uint16_t>& entries,
                                std::size_t symbol_bytes = sizeof(std::uint64_t)) {
  constexpr std::uint32_t kFunctionOverride = 7;
  constexpr std::size_t kBlockHeader = 8;
  constexpr std::size_t kOverrideHeader = 16;
  constexpr std::uint32_t kOriginalRva = 0x5000;
  constexpr std::uint32_t kOverridingRva = 0x6000;
  Bytes block;
  Put(block, 0, page);
  for (std::size_t i = 0; i < entries.size(); ++i) {
    Put(block, kBlockHeader + (i * sizeof(std::uint16_t)), entries.at(i));
  }
  PadTo4(block);
  Put(block, sizeof(std::uint32_t), static_cast<std::uint32_t>(block.size()));
  Bytes override_entry;
  Put(override_entry, 0, kOriginalRva);
  Put(override_entry, 2 * sizeof(std::uint32_t), static_cast<std::uint32_t>(sizeof(std::uint32_t)));
  Put(override_entry, 3 * sizeof(std::uint32_t), static_cast<std::uint32_t>(block.size()));
  Put(override_entry, kOverrideHeader, kOverridingRva);
  override_entry.insert(override_entry.end(), block.begin(), block.end());
  Bytes body;
  Put(body, 0, static_cast<std::uint32_t>(override_entry.size()));
  body.insert(body.end(), override_entry.begin(), override_entry.end());
  Bytes table;
  Put(table, 0, std::uint32_t{1});
  const std::size_t entry = 2 * sizeof(std::uint32_t);
  if (symbol_bytes == sizeof(std::uint64_t)) {
    Put(table, entry, std::uint64_t{kFunctionOverride});
  } else {
    Put(table, entry, kFunctionOverride);
  }
  Put(table, entry + symbol_bytes, static_cast<std::uint32_t>(body.size()));
  table.insert(table.end(), body.begin(), body.end());
  Put(table, sizeof(std::uint32_t), static_cast<std::uint32_t>(table.size() - entry));
  return table;
}

}  // namespace qi::pe::testing
