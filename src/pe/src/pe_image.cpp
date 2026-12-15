#include "qi/pe/pe_image.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bytes.h"

namespace qi::pe {
namespace {

using detail::ReadAt;
using detail::Slice;

constexpr std::uint16_t kDosMagic = 0x5A4D;         // "MZ"
constexpr std::uint32_t kPeSignature = 0x00004550;  // "PE\0\0"
constexpr std::uint16_t kPe32Magic = 0x10B;
constexpr std::uint16_t kPe32PlusMagic = 0x20B;
constexpr std::size_t kLfanewOffset = 0x3C;
constexpr std::size_t kFileHeaderSize = 20;
constexpr std::size_t kSignatureSize = 4;
constexpr std::size_t kSectionHeaderSize = 40;
constexpr std::size_t kDataDirectorySize = 8;
constexpr std::uint32_t kMaxDataDirectories = 16;
constexpr std::size_t kExportDirectoryIndex = 0;
constexpr std::size_t kResourceDirectoryIndex = 2;

// File header fields, from its start.
constexpr std::size_t kMachine = 0;
constexpr std::size_t kNumberOfSections = 2;
constexpr std::size_t kTimeDateStamp = 4;
constexpr std::size_t kSizeOfOptionalHeader = 16;
constexpr std::size_t kCharacteristics = 18;

// Optional header fields, from its start; PE32 and PE32+ differ.
struct OptionalLayout {
  std::size_t image_base;
  std::size_t image_base_size;
  std::size_t directory_count;
  std::size_t directories;
};
constexpr OptionalLayout kPe32Layout{
    .image_base = 28, .image_base_size = 4, .directory_count = 92, .directories = 96};
constexpr OptionalLayout kPe32PlusLayout{
    .image_base = 24, .image_base_size = 8, .directory_count = 108, .directories = 112};
constexpr std::size_t kSizeOfImage = 56;
constexpr std::size_t kDllCharacteristics = 70;

// Section header fields.
constexpr std::size_t kVirtualSize = 8;
constexpr std::size_t kVirtualAddress = 12;
constexpr std::size_t kSizeOfRawData = 16;
constexpr std::size_t kPointerToRawData = 20;

// IMAGE_EXPORT_DIRECTORY.
constexpr std::size_t kExportDirectorySize = 40;
constexpr std::size_t kNumberOfNames = 24;
constexpr std::size_t kAddressOfNames = 32;

// Resource directory.
constexpr std::size_t kResourceDirectorySize = 16;
constexpr std::size_t kNamedEntries = 12;
constexpr std::size_t kIdEntries = 14;
constexpr std::size_t kResourceEntrySize = 8;
constexpr std::size_t kResourceDataEntrySize = 16;
constexpr std::uint32_t kHighBit = 0x80000000U;
constexpr std::uint32_t kRtVersion = 16;

[[nodiscard]] Error BadImage(std::wstring what) {
  return Error::Win32(kErrorBadExeFormat, std::move(what));
}

// An RVA and a byte count.
struct RvaRange {
  std::uint32_t rva = 0;
  std::size_t size = 0;
};

// The file bytes of `range`: inside one section's file data and the file.
[[nodiscard]] std::optional<std::span<const std::byte>> AtRva(std::span<const std::byte> image,
                                                              const ImageHeaders& headers,
                                                              RvaRange range) noexcept {
  const auto [rva, size] = range;
  for (const Section& section : headers.sections) {
    if (rva < section.virtual_address) {
      continue;
    }
    const std::size_t into = rva - section.virtual_address;
    if (into >= section.raw_size || section.raw_size - into < size) {
      continue;
    }
    return Slice(image, std::size_t{section.raw_offset} + into, size);
  }
  return std::nullopt;
}

// From `rva` to the end of its section's file data.
[[nodiscard]] std::optional<std::span<const std::byte>> SectionRest(
    std::span<const std::byte> image, const ImageHeaders& headers, std::uint32_t rva) noexcept {
  for (const Section& section : headers.sections) {
    if (rva >= section.virtual_address && rva - section.virtual_address < section.raw_size) {
      const std::size_t into = rva - section.virtual_address;
      return Slice(image, std::size_t{section.raw_offset} + into, section.raw_size - into);
    }
  }
  return std::nullopt;
}

}  // namespace

Result<ImageHeaders> ParseHeaders(std::span<const std::byte> image) {
  const std::optional<std::uint16_t> dos_magic = ReadAt<std::uint16_t>(image, 0);
  const std::optional<std::uint32_t> lfanew = ReadAt<std::uint32_t>(image, kLfanewOffset);
  if (!dos_magic || *dos_magic != kDosMagic || !lfanew) {
    return std::unexpected(BadImage(L"DOS header: no MZ signature"));
  }
  const std::optional<std::uint32_t> signature = ReadAt<std::uint32_t>(image, *lfanew);
  if (!signature || *signature != kPeSignature) {
    return std::unexpected(BadImage(std::format(L"PE signature at 0x{:X}: missing", *lfanew)));
  }
  const std::size_t file_header = std::size_t{*lfanew} + kSignatureSize;
  const std::optional<std::span<const std::byte>> file = Slice(image, file_header, kFileHeaderSize);
  if (!file) {
    return std::unexpected(BadImage(std::format(L"file header at 0x{:X}: truncated", file_header)));
  }
  ImageHeaders headers;
  const auto machine = ReadAt<std::uint16_t>(*file, kMachine);
  const auto section_count = ReadAt<std::uint16_t>(*file, kNumberOfSections);
  const auto stamp = ReadAt<std::uint32_t>(*file, kTimeDateStamp);
  const auto optional_size = ReadAt<std::uint16_t>(*file, kSizeOfOptionalHeader);
  const auto characteristics = ReadAt<std::uint16_t>(*file, kCharacteristics);
  if (!machine || !section_count || !stamp || !optional_size || !characteristics) {
    return std::unexpected(BadImage(L"file header: truncated"));
  }
  headers.machine = *machine;
  headers.time_date_stamp = *stamp;
  headers.characteristics = *characteristics;

  const std::size_t optional_start = file_header + kFileHeaderSize;
  const std::optional<std::span<const std::byte>> optional =
      Slice(image, optional_start, *optional_size);
  const std::optional<std::uint16_t> magic =
      optional ? ReadAt<std::uint16_t>(*optional, 0) : std::nullopt;
  if (!magic || (*magic != kPe32Magic && *magic != kPe32PlusMagic)) {
    return std::unexpected(BadImage(
        std::format(L"optional header at 0x{:X}: truncated or unknown magic", optional_start)));
  }
  headers.pe32_plus = *magic == kPe32PlusMagic;
  const OptionalLayout& layout = headers.pe32_plus ? kPe32PlusLayout : kPe32Layout;
  const std::optional<std::uint64_t> base =
      headers.pe32_plus
          ? ReadAt<std::uint64_t>(*optional, layout.image_base)
          : ReadAt<std::uint32_t>(*optional, layout.image_base).transform([](std::uint32_t value) {
              return std::uint64_t{value};
            });
  const auto size_of_image = ReadAt<std::uint32_t>(*optional, kSizeOfImage);
  const auto dll_characteristics = ReadAt<std::uint16_t>(*optional, kDllCharacteristics);
  const auto directory_count = ReadAt<std::uint32_t>(*optional, layout.directory_count);
  if (!base || !size_of_image || !dll_characteristics || !directory_count) {
    return std::unexpected(BadImage(std::format(L"optional header at 0x{:X}: {} bytes, truncated",
                                                optional_start, *optional_size)));
  }
  headers.image_base = *base;
  headers.size_of_image = *size_of_image;
  headers.dll_characteristics = *dll_characteristics;
  const std::uint32_t directories = std::min(*directory_count, kMaxDataDirectories);
  for (std::size_t index : {kExportDirectoryIndex, kResourceDirectoryIndex}) {
    if (index >= directories) {
      continue;
    }
    const std::size_t at = layout.directories + (index * kDataDirectorySize);
    const auto rva = ReadAt<std::uint32_t>(*optional, at);
    const auto size = ReadAt<std::uint32_t>(*optional, at + sizeof(std::uint32_t));
    if (!rva || !size) {
      return std::unexpected(BadImage(std::format(
          L"data directory {} outside the {}-byte optional header", index, *optional_size)));
    }
    DataDirectory& directory =
        index == kExportDirectoryIndex ? headers.export_directory : headers.resource_directory;
    directory = DataDirectory{.rva = *rva, .size = *size};
  }

  if (*section_count > kMaxSections) {
    return std::unexpected(
        BadImage(std::format(L"{} sections, more than {}", *section_count, kMaxSections)));
  }
  const std::size_t table = optional_start + *optional_size;
  headers.sections.reserve(*section_count);
  for (std::size_t i = 0; i < *section_count; ++i) {
    const std::optional<std::span<const std::byte>> entry =
        Slice(image, table + (i * kSectionHeaderSize), kSectionHeaderSize);
    if (!entry) {
      return std::unexpected(
          BadImage(std::format(L"section header {} of {} at 0x{:X}: truncated", i, *section_count,
                               table + (i * kSectionHeaderSize))));
    }
    Section section;
    std::memcpy(section.name.data(), entry->data(), kSectionNameBytes);
    section.virtual_size = ReadAt<std::uint32_t>(*entry, kVirtualSize).value_or(0);
    section.virtual_address = ReadAt<std::uint32_t>(*entry, kVirtualAddress).value_or(0);
    section.raw_size = ReadAt<std::uint32_t>(*entry, kSizeOfRawData).value_or(0);
    section.raw_offset = ReadAt<std::uint32_t>(*entry, kPointerToRawData).value_or(0);
    headers.sections.push_back(section);
  }
  return headers;
}

Result<std::vector<std::string>> ExportNames(std::span<const std::byte> image,
                                             const ImageHeaders& headers) {
  std::vector<std::string> names;
  if (headers.export_directory.rva == 0) {
    return names;
  }
  const std::optional<std::span<const std::byte>> directory =
      AtRva(image, headers, {.rva = headers.export_directory.rva, .size = kExportDirectorySize});
  if (!directory) {
    return std::unexpected(
        BadImage(std::format(L"export directory at RVA 0x{:X}: outside the "
                             L"file data",
                             headers.export_directory.rva)));
  }
  const auto count = ReadAt<std::uint32_t>(*directory, kNumberOfNames);
  const auto table_rva = ReadAt<std::uint32_t>(*directory, kAddressOfNames);
  if (!count || !table_rva) {
    return std::unexpected(BadImage(L"export directory: truncated"));
  }
  if (*count > kMaxExportNames) {
    return std::unexpected(BadImage(
        std::format(L"export directory: {} names, more than {}", *count, kMaxExportNames)));
  }
  // The table must fit in one section's file data.
  const std::optional<std::span<const std::byte>> table =
      std::size_t{*count} <= image.size() / sizeof(std::uint32_t)
          ? AtRva(image, headers,
                  {.rva = *table_rva, .size = std::size_t{*count} * sizeof(std::uint32_t)})
          : std::nullopt;
  if (!table) {
    return std::unexpected(BadImage(std::format(
        L"export name table at RVA 0x{:X}, {} names: outside the file data", *table_rva, *count)));
  }
  names.reserve(*count);
  // Name RVAs can repeat one long name; copying stops at the file's size.
  std::size_t copied = 0;
  for (std::size_t i = 0; i < *count; ++i) {
    const auto name_rva = ReadAt<std::uint32_t>(*table, i * sizeof(std::uint32_t));
    const std::optional<std::span<const std::byte>> rest =
        name_rva ? SectionRest(image, headers, *name_rva) : std::nullopt;
    if (!rest) {
      return std::unexpected(
          BadImage(std::format(L"export name {} of {}: outside the file data", i, *count)));
    }
    const std::span<const std::byte> limited = rest->first(std::min(rest->size(), kMaxExportName));
    const auto nul = std::ranges::find(limited, std::byte{0});
    if (nul == limited.end()) {
      return std::unexpected(
          BadImage(std::format(L"export name {} of {}: no terminating NUL", i, *count)));
    }
    std::string name(static_cast<std::size_t>(nul - limited.begin()), '\0');
    copied += name.size();
    if (copied > image.size()) {
      return std::unexpected(BadImage(std::format(
          L"export name {} of {}: names past the file's {} bytes", i, *count, image.size())));
    }
    std::memcpy(name.data(), limited.data(), name.size());
    names.push_back(std::move(name));
  }
  return names;
}

std::optional<FileRange> ExportFileRange(const ImageHeaders& headers) noexcept {
  const DataDirectory& directory = headers.export_directory;
  if (directory.rva == 0 || directory.size == 0) {
    return std::nullopt;
  }
  for (const Section& section : headers.sections) {
    if (directory.rva < section.virtual_address) {
      continue;
    }
    const std::uint32_t into = directory.rva - section.virtual_address;
    if (into < section.raw_size && section.raw_size - into >= directory.size) {
      return FileRange{.offset = std::uint64_t{section.raw_offset} + into, .size = directory.size};
    }
  }
  return std::nullopt;
}

Result<std::vector<std::string>> ExportNamesInBlock(std::span<const std::byte> block,
                                                    const ImageHeaders& headers) {
  // An image whose one section is the block, at file offset 0.
  ImageHeaders block_headers;
  block_headers.export_directory = headers.export_directory;
  block_headers.sections.push_back(
      Section{.name = {},
              .virtual_address = headers.export_directory.rva,
              .virtual_size = headers.export_directory.size,
              .raw_offset = 0,
              .raw_size = static_cast<std::uint32_t>(
                  std::min<std::size_t>(block.size(), headers.export_directory.size))});
  return ExportNames(block, block_headers);
}

namespace {

// The first entry of the resource directory at `offset` in `resources` whose ID equals `id`, or
// the first entry of any kind when `id` is nullopt. Returns the entry's OffsetToData word.
[[nodiscard]] Result<std::optional<std::uint32_t>> FindEntry(std::span<const std::byte> resources,
                                                             std::size_t offset,
                                                             std::optional<std::uint32_t> id) {
  const auto named = ReadAt<std::uint16_t>(resources, offset + kNamedEntries);
  const auto ids = ReadAt<std::uint16_t>(resources, offset + kIdEntries);
  if (!named || !ids) {
    return std::unexpected(
        BadImage(std::format(L"resource directory at +0x{:X}: truncated", offset)));
  }
  const std::size_t count = std::size_t{*named} + *ids;
  const std::size_t first = offset + kResourceDirectorySize;
  if (!Slice(resources, first, count * kResourceEntrySize)) {
    return std::unexpected(BadImage(
        std::format(L"resource directory at +0x{:X}: {} entries past the section", offset, count)));
  }
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t at = first + (i * kResourceEntrySize);
    const std::uint32_t name = ReadAt<std::uint32_t>(resources, at).value_or(0);
    const std::uint32_t data =
        ReadAt<std::uint32_t>(resources, at + sizeof(std::uint32_t)).value_or(0);
    if (!id || ((name & kHighBit) == 0 && name == *id)) {
      return std::optional<std::uint32_t>(data);
    }
  }
  return std::optional<std::uint32_t>();
}

}  // namespace

Result<std::span<const std::byte>> FindVersionResource(std::span<const std::byte> image,
                                                       const ImageHeaders& headers) {
  if (headers.resource_directory.rva == 0) {
    return std::unexpected(
        Error::Win32(kErrorResourceTypeNotFound, L"version resource: no resource directory"));
  }
  const std::optional<std::span<const std::byte>> resources =
      SectionRest(image, headers, headers.resource_directory.rva);
  if (!resources) {
    return std::unexpected(
        BadImage(std::format(L"resource directory at RVA 0x{:X}: outside the file data",
                             headers.resource_directory.rva)));
  }
  // Type, then name, then language: each level's entry points at the next directory.
  std::size_t offset = 0;
  std::optional<std::uint32_t> wanted = kRtVersion;
  constexpr int kLevels = 3;
  for (int level = 0; level < kLevels; ++level) {
    const Result<std::optional<std::uint32_t>> entry = FindEntry(*resources, offset, wanted);
    if (!entry) {
      return std::unexpected(entry.error());
    }
    if (!entry->has_value()) {
      return std::unexpected(
          Error::Win32(kErrorResourceTypeNotFound, L"version resource: none in the image"));
    }
    const std::uint32_t data = **entry;
    const bool subdirectory = (data & kHighBit) != 0;
    if (subdirectory != (level < kLevels - 1)) {
      return std::unexpected(BadImage(std::format(
          L"resource directory level {}: entry 0x{:X} has the wrong kind", level, data)));
    }
    offset = data & ~kHighBit;
    wanted = std::nullopt;
  }
  const auto data_rva = ReadAt<std::uint32_t>(*resources, offset);
  const auto data_size = ReadAt<std::uint32_t>(*resources, offset + sizeof(std::uint32_t));
  if (!data_rva || !data_size || !Slice(*resources, offset, kResourceDataEntrySize)) {
    return std::unexpected(
        BadImage(std::format(L"resource data entry at +0x{:X}: truncated", offset)));
  }
  const std::optional<std::span<const std::byte>> data =
      AtRva(image, headers, {.rva = *data_rva, .size = *data_size});
  if (!data) {
    return std::unexpected(
        BadImage(std::format(L"version resource at RVA 0x{:X}, {} bytes: outside the file data",
                             *data_rva, *data_size)));
  }
  return *data;
}

}  // namespace qi::pe
