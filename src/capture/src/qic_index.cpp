#include "qic_index.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "byte_fields.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/native/sha256.h"
#include "qic_format.h"
#include "qic_records.h"

namespace qi::capture::detail {
namespace {

constexpr std::uint32_t kErrorBadFormat = 11;          // ERROR_BAD_FORMAT
constexpr std::uint32_t kErrorFileTooLarge = 223;      // ERROR_FILE_TOO_LARGE
constexpr std::uint32_t kErrorUnknownRevision = 1305;  // ERROR_UNKNOWN_REVISION
constexpr std::uint32_t kErrorFileCorrupt = 1392;      // ERROR_FILE_CORRUPT

[[nodiscard]] std::wstring_view NameOf(SectionKind kind) {
  switch (kind) {
    case SectionKind::kHeader:
      return L"header";
    case SectionKind::kCounts:
      return L"counts";
    case SectionKind::kChunk:
      return L"chunk";
    case SectionKind::kFrames:
      return L"frames";
    case SectionKind::kModules:
      return L"modules";
    case SectionKind::kProcesses:
      return L"processes";
    case SectionKind::kStrings:
      return L"strings";
    case SectionKind::kNames:
      return L"names";
  }
  return L"unknown";
}

[[nodiscard]] bool StartsWith(std::span<const std::byte> bytes, std::string_view text) {
  return std::ranges::equal(bytes, std::as_bytes(std::span(text)));
}

// The preamble: whether this is a capture file of the version read here.
[[nodiscard]] Result<void> CheckPreamble(const QicSource& source) {
  if (source.size < kPreambleBytes) {
    return std::unexpected(Error::Win32(kErrorBadFormat, L"too short for a capture file"));
  }
  const Result<std::vector<std::byte>> bytes =
      ReadExactly(source, {.offset = 0, .count = kPreambleBytes});
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  ByteReader from(*bytes);
  if (!StartsWith(from.TakeBytes(kQicMagic.size()), kQicMagic)) {
    return std::unexpected(Error::Win32(kErrorBadFormat, L"not a capture file"));
  }
  if (const auto version = from.Take<std::uint32_t>(); version != kQicVersion) {
    return std::unexpected(
        Error::Win32(kErrorUnknownRevision, std::format(L"capture file version {}", version)));
  }
  if (from.Take<std::uint32_t>() != kHeaderBytes) {
    return std::unexpected(CorruptAt(0, L"the size of the header"));
  }
  return {};
}

struct Trailer {
  std::uint64_t offset = 0;
  std::uint32_t entries = 0;
};

// The index's bytes, compared with the trailer's hash.
[[nodiscard]] Result<std::vector<std::byte>> ReadIndexBytes(const QicSource& source,
                                                            Trailer& trailer) {
  if (source.size < kHeaderBytes + kTrailerBytes) {
    return std::unexpected(CorruptAt(source.size, L"the file ends in its header"));
  }
  const std::uint64_t at = source.size - kTrailerBytes;
  const Result<std::vector<std::byte>> end =
      ReadExactly(source, {.offset = at, .count = kTrailerBytes});
  if (!end) {
    return std::unexpected(end.error());
  }
  ByteReader from(*end);
  trailer.offset = from.Take<std::uint64_t>();
  trailer.entries = from.Take<std::uint32_t>();
  const auto reserved = from.Take<std::uint32_t>();
  const std::span<const std::byte> digest = from.TakeBytes(native::kSha256Bytes);
  if (!StartsWith(from.TakeBytes(kQicEndMagic.size()), kQicEndMagic)) {
    return std::unexpected(CorruptAt(at, L"no trailer: the file is cut or damaged"));
  }
  if (reserved != 0 || trailer.entries < kFewestSections || trailer.entries > kMostSections) {
    return std::unexpected(CorruptAt(at, L"the trailer"));
  }
  const std::uint64_t bytes = std::uint64_t{trailer.entries} * kIndexEntryBytes;
  if (trailer.offset > at || at - trailer.offset != bytes) {
    return std::unexpected(CorruptAt(at, L"the trailer's place of the index"));
  }
  Result<std::vector<std::byte>> index =
      ReadExactly(source, {.offset = trailer.offset, .count = bytes});
  if (!index) {
    return index;
  }
  const Result<native::Sha256Digest> actual = native::DigestOf(*index);
  if (!actual) {
    return std::unexpected(actual.error());
  }
  if (!std::ranges::equal(*actual, digest)) {
    return std::unexpected(CorruptAt(trailer.offset, L"the hash of the index"));
  }
  return index;
}

// Whether `entry` can come after `before` in a file.
[[nodiscard]] bool Follows(const IndexEntry& before, const IndexEntry& entry) {
  switch (entry.kind) {
    case SectionKind::kHeader:
      return false;
    case SectionKind::kCounts:
      return before.kind == SectionKind::kHeader && entry.segment == 0;
    case SectionKind::kNames:
      // Never right after the header: a file has kFewestSections, and nothing follows the names.
      return before.kind != SectionKind::kNames && entry.segment == 0;
    case SectionKind::kChunk:
    case SectionKind::kFrames:
    case SectionKind::kModules:
    case SectionKind::kProcesses:
    case SectionKind::kStrings:
      break;
  }
  const bool starts = entry.kind == SectionKind::kChunk;
  if (before.kind == SectionKind::kCounts) {
    return starts && entry.segment == 0;
  }
  if (before.kind == SectionKind::kHeader || before.kind == SectionKind::kNames) {
    return false;
  }
  return entry.segment == before.segment ? entry.kind >= before.kind
                                         : starts && entry.segment == before.segment + 1;
}

// Whether `length` bytes can hold `count` records of the section's kind.
[[nodiscard]] bool CountFits(const IndexEntry& entry) {
  const std::uint64_t count = entry.count;
  const auto holds = [&](std::uint64_t record) { return count * record == entry.length; };
  switch (entry.kind) {
    case SectionKind::kHeader:
      return count == 1 && entry.length == kHeaderBytes;
    case SectionKind::kCounts:
    case SectionKind::kNames:
      return count == 1;
    case SectionKind::kChunk:
      return count != 0 && count * kRowBytes <= entry.length &&
             (entry.length - (count * kRowBytes)) % kFrameNumberBytes == 0;
    case SectionKind::kFrames:
      return holds(kFrameBytes);
    case SectionKind::kModules:
      return holds(kModuleBytes);
    case SectionKind::kProcesses:
      return holds(kProcessBytes);
    case SectionKind::kStrings:
      return count != 0 && count * kLeastStringBytes <= entry.length;
  }
  return false;
}

[[nodiscard]] bool SizesFit(const IndexEntry& entry) {
  if (entry.length == 0 || entry.length > kSectionBytes) {
    return false;
  }
  return entry.coding == SectionCoding::kStored
             ? entry.stored == entry.length
             : entry.stored != 0 && entry.stored < entry.length &&
                   entry.kind != SectionKind::kHeader;
}

// What is wrong with `entry`, which comes after `before` (null for the first) and must begin at
// `offset`; empty for nothing.
[[nodiscard]] std::wstring_view ProblemOf(const IndexEntry* before, const IndexEntry& entry,
                                          std::uint64_t offset) {
  if (before == nullptr ? entry.kind != SectionKind::kHeader || entry.segment != 0
                        : !Follows(*before, entry)) {
    return L"a section out of order";
  }
  if (entry.offset != offset) {
    return L"the offset in the index";
  }
  if (!SizesFit(entry)) {
    return L"the size in the index";
  }
  return CountFits(entry) ? std::wstring_view() : L"the count in the index";
}

}  // namespace

Error CorruptAt(std::uint64_t offset, std::wstring_view what) {
  return Error::Win32(kErrorFileCorrupt, std::format(L"{}, at offset {}", what, offset));
}

Error CorruptSection(const IndexEntry& entry, std::wstring_view what) {
  return Error::Win32(kErrorFileCorrupt,
                      std::format(L"{}, in {} of segment {} at offset {}", what, NameOf(entry.kind),
                                  entry.segment, entry.offset));
}

Result<std::vector<std::byte>> ReadExactly(const QicSource& source, native::ByteRange range) {
  Result<std::vector<std::byte>> bytes = source.read(range);
  if (bytes && bytes->size() != range.count) {
    return std::unexpected(CorruptAt(range.offset + bytes->size(), L"the file ends too early"));
  }
  return bytes;
}

Result<std::vector<IndexEntry>> ReadIndex(const QicSource& source, std::uint64_t content_bytes) {
  if (const Result<void> known = CheckPreamble(source); !known) {
    return std::unexpected(known.error());
  }
  Trailer trailer;
  const Result<std::vector<std::byte>> bytes = ReadIndexBytes(source, trailer);
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  std::vector<IndexEntry> entries;
  entries.reserve(trailer.entries);
  ByteReader from(*bytes);
  std::uint64_t offset = 0;
  std::uint64_t content = 0;
  for (std::uint32_t i = 0; i < trailer.entries; ++i) {
    IndexEntry entry;
    if (!TakeIndexEntry(from, entry)) {
      return std::unexpected(CorruptAt(trailer.offset + (std::uint64_t{i} * kIndexEntryBytes),
                                       L"an unknown kind or coding in the index"));
    }
    const std::wstring_view problem =
        ProblemOf(entries.empty() ? nullptr : &entries.back(), entry, offset);
    if (!problem.empty()) {
      return std::unexpected(CorruptSection(entry, problem));
    }
    offset += entry.stored;
    content += entry.length;
    entries.push_back(entry);
  }
  if (offset != trailer.offset || entries.back().kind != SectionKind::kNames) {
    return std::unexpected(CorruptAt(offset, L"the sections do not end at the index"));
  }
  if (content > content_bytes) {
    return std::unexpected(Error::Win32(
        kErrorFileTooLarge, std::format(L"capture file with {} bytes of content", content)));
  }
  return entries;
}

}  // namespace qi::capture::detail
