#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "bytes.h"
#include "qi/pe/pe_image.h"

namespace qi::pe {
namespace {

using detail::BadImage;
using detail::ReadAt;
using Bytes = std::vector<std::byte>;

constexpr std::size_t kDirectorySize = 16;
constexpr std::size_t kNamedEntries = 12;
constexpr std::size_t kIdEntries = 14;
constexpr std::size_t kEntrySize = 8;
constexpr std::size_t kDataEntrySize = 16;
constexpr std::uint32_t kHighBit = 0x80000000U;
constexpr std::uint32_t kRtVersion = 16;

// How far an entry is wanted, from its name or ID field: the lowest rank first, nullopt never.
using EntryRank = std::optional<int> (*)(std::uint32_t name);

[[nodiscard]] std::optional<int> RankOfType(std::uint32_t name) {
  return name == kRtVersion ? std::optional(0) : std::nullopt;
}
[[nodiscard]] std::optional<int> RankOfName(std::uint32_t /*name*/) { return 0; }
[[nodiscard]] std::optional<int> RankOfLanguage(std::uint32_t name) {
  constexpr int kNoLanguageId = 4;  // After every rank of LanguageRank.
  return (name & kHighBit) != 0 ? kNoLanguageId : LanguageRank(static_cast<std::uint16_t>(name));
}
// Type, then name, then language: each level's entry points at the next directory.
constexpr std::array<EntryRank, 3> kLevels = {&RankOfType, &RankOfName, &RankOfLanguage};

// The file's bytes from the resource directory to the end of its section.
struct Resources {
  FileRange file;
  const ReadRange* read = nullptr;
};

// `size` bytes at `offset` of the resources; nullopt when they are not all there.
[[nodiscard]] Result<std::optional<Bytes>> ReadPart(const Resources& resources, FileRange part) {
  if (part.offset > resources.file.size || resources.file.size - part.offset < part.size) {
    return std::nullopt;
  }
  Result<Bytes> bytes =
      (*resources.read)({.offset = resources.file.offset + part.offset, .size = part.size});
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  return bytes->size() == part.size ? std::optional<Bytes>(*std::move(bytes)) : std::nullopt;
}

// `size` bytes of file data at `rva`, inside one section and the file.
[[nodiscard]] std::optional<FileRange> FileRangeAt(const ImageHeaders& headers,
                                                   std::uint64_t file_size, DataDirectory wanted) {
  for (const Section& section : headers.sections) {
    if (wanted.rva < section.virtual_address) {
      continue;
    }
    const std::uint32_t into = wanted.rva - section.virtual_address;
    if (into >= section.raw_size || section.raw_size - into < wanted.size) {
      continue;
    }
    const std::uint64_t offset = std::uint64_t{section.raw_offset} + into;
    return offset <= file_size && file_size - offset >= wanted.size
               ? std::optional(FileRange{.offset = offset, .size = wanted.size})
               : std::nullopt;
  }
  return std::nullopt;
}

// From the resource directory to the end of its section's file data.
[[nodiscard]] std::optional<FileRange> ResourceRange(const ImageHeaders& headers,
                                                     std::uint64_t file_size) {
  const std::uint32_t rva = headers.resource_directory.rva;
  const auto section = std::ranges::find_if(headers.sections, [rva](const Section& candidate) {
    return rva >= candidate.virtual_address && rva - candidate.virtual_address < candidate.raw_size;
  });
  if (section == headers.sections.end()) {
    return std::nullopt;
  }
  return FileRangeAt(headers, file_size,
                     {.rva = rva, .size = section->raw_size - (rva - section->virtual_address)});
}

// The OffsetToData word of the entry `rank` puts first in the directory at `offset`, the first of
// equals; nullopt when it wants none.
[[nodiscard]] Result<std::optional<std::uint32_t>> FindEntry(const Resources& resources,
                                                             std::uint32_t offset, EntryRank rank) {
  const Result<std::optional<Bytes>> directory =
      ReadPart(resources, {.offset = offset, .size = kDirectorySize});
  if (!directory) {
    return std::unexpected(directory.error());
  }
  if (!directory->has_value()) {
    return std::unexpected(
        BadImage(std::format(L"resource directory at +0x{:X}: truncated", offset)));
  }
  const std::size_t count =
      std::size_t{ReadAt<std::uint16_t>(**directory, kNamedEntries).value_or(0)} +
      ReadAt<std::uint16_t>(**directory, kIdEntries).value_or(0);
  // At most 1 MiB: both counts are 16 bits.
  const Result<std::optional<Bytes>> entries =
      ReadPart(resources, {.offset = std::uint64_t{offset} + kDirectorySize,
                           .size = std::uint64_t{count} * kEntrySize});
  if (!entries) {
    return std::unexpected(entries.error());
  }
  if (!entries->has_value()) {
    return std::unexpected(BadImage(
        std::format(L"resource directory at +0x{:X}: {} entries past the section", offset, count)));
  }
  std::optional<int> best;
  std::optional<std::uint32_t> data;
  for (std::size_t at = 0; at < count * kEntrySize; at += kEntrySize) {
    const std::optional<int> found = rank(ReadAt<std::uint32_t>(**entries, at).value_or(0));
    if (found && (!best || *found < *best)) {
      best = found;
      data = ReadAt<std::uint32_t>(**entries, at + sizeof(std::uint32_t));
    }
  }
  return data;
}

}  // namespace

int LanguageRank(std::uint16_t language) noexcept {
  constexpr std::uint16_t kEnglishUs = 0x0409;
  constexpr std::uint16_t kPrimaryMask = 0x03FF;
  constexpr std::uint16_t kEnglish = 0x09;
  constexpr std::uint16_t kNeutral = 0;
  if (language == kEnglishUs) {
    return 0;
  }
  const auto primary = static_cast<std::uint16_t>(language & kPrimaryMask);
  if (primary == kEnglish) {
    return 1;
  }
  return primary == kNeutral ? 2 : 3;
}

Result<FileRange> FindVersionRange(const ImageHeaders& headers, std::uint64_t file_size,
                                   const ReadRange& read) {
  if (headers.resource_directory.rva == 0) {
    return std::unexpected(
        Error::Win32(kErrorResourceTypeNotFound, L"version resource: no resource directory"));
  }
  const std::optional<FileRange> range = ResourceRange(headers, file_size);
  if (!range) {
    return std::unexpected(
        BadImage(std::format(L"resource directory at RVA 0x{:X}: outside the file data",
                             headers.resource_directory.rva)));
  }
  const Resources resources{.file = *range, .read = &read};
  std::uint32_t offset = 0;
  for (std::size_t level = 0; level < kLevels.size(); ++level) {
    const Result<std::optional<std::uint32_t>> entry =
        FindEntry(resources, offset, kLevels.at(level));
    if (!entry) {
      return std::unexpected(entry.error());
    }
    if (!entry->has_value()) {
      return std::unexpected(
          Error::Win32(kErrorResourceTypeNotFound, L"version resource: none in the image"));
    }
    const std::uint32_t data = **entry;
    const bool subdirectory = (data & kHighBit) != 0;
    if (subdirectory != (level < kLevels.size() - 1)) {
      return std::unexpected(BadImage(std::format(
          L"resource directory level {}: entry 0x{:X} has the wrong kind", level, data)));
    }
    offset = data & ~kHighBit;
  }
  const Result<std::optional<Bytes>> entry =
      ReadPart(resources, {.offset = offset, .size = kDataEntrySize});
  if (!entry) {
    return std::unexpected(entry.error());
  }
  if (!entry->has_value()) {
    return std::unexpected(
        BadImage(std::format(L"resource data entry at +0x{:X}: truncated", offset)));
  }
  const DataDirectory data{
      .rva = ReadAt<std::uint32_t>(**entry, 0).value_or(0),
      .size = ReadAt<std::uint32_t>(**entry, sizeof(std::uint32_t)).value_or(0)};
  const std::optional<FileRange> found = FileRangeAt(headers, file_size, data);
  if (!found) {
    return std::unexpected(BadImage(std::format(
        L"version resource at RVA 0x{:X}, {} bytes: outside the file data", data.rva, data.size)));
  }
  return *found;
}

Result<std::span<const std::byte>> FindVersionResource(std::span<const std::byte> image,
                                                       const ImageHeaders& headers) {
  // FindVersionRange asks only for ranges inside `image`.
  const auto slice = [image](FileRange range) {
    return image.subspan(static_cast<std::size_t>(range.offset),
                         static_cast<std::size_t>(range.size));
  };
  return FindVersionRange(headers, image.size(),
                          [&slice](FileRange range) -> Result<Bytes> {
                            const std::span<const std::byte> part = slice(range);
                            return Bytes(part.begin(), part.end());
                          })
      .transform(slice);
}

Result<std::vector<std::byte>> ReadVersionResource(const ImageHeaders& headers,
                                                   std::uint64_t file_size, const ReadRange& read) {
  const Result<FileRange> found = FindVersionRange(headers, file_size, read);
  if (!found) {
    return std::unexpected(found.error());
  }
  return read({.offset = found->offset, .size = std::min(found->size, kMaxVersionResource)});
}

}  // namespace qi::pe
