#include "qi/pe/debug_info.h"

#include <algorithm>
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

using detail::BadImage;
using detail::ReadAt;

// IMAGE_DEBUG_DIRECTORY.
constexpr std::size_t kDebugEntrySize = 28;
constexpr std::size_t kEntryType = 12;
constexpr std::size_t kEntrySizeOfData = 16;
constexpr std::size_t kEntryPointerToRawData = 24;
constexpr std::uint32_t kCodeViewType = 2;  // IMAGE_DEBUG_TYPE_CODEVIEW

// The RSDS record: signature, GUID, age, then the path with its NUL.
constexpr std::uint32_t kRsdsSignature = 0x53445352;  // "RSDS"
constexpr std::size_t kRsdsGuid = 4;
constexpr std::size_t kRsdsAge = 20;
constexpr std::size_t kRsdsPath = 24;

// The MSF 7.00 superblock.
constexpr std::string_view kMsfMagic(
    "Microsoft C/C++ MSF 7.00\r\n\x1a"
    "DS\0\0\0",
    32);
constexpr std::size_t kSuperblockSize = 56;
constexpr std::size_t kBlockSize = 32;
constexpr std::size_t kNumBlocks = 40;
constexpr std::size_t kNumDirectoryBytes = 44;
constexpr std::size_t kBlockMapAddr = 52;
constexpr std::uint32_t kMinBlockSize = 512;
constexpr std::uint32_t kMaxBlockSize = 65536;
constexpr std::uint32_t kNilStream = 0xFFFFFFFF;

// The streams read, and the bytes read of each.
constexpr std::uint32_t kInfoStream = 1;
constexpr std::uint32_t kDbiStream = 3;
constexpr std::size_t kInfoHeaderSize = 28;  // Version, Signature, Age, GUID.
constexpr std::size_t kInfoAge = 8;
constexpr std::size_t kInfoGuid = 12;
constexpr std::size_t kDbiHeaderPrefix = 12;  // VersionSignature, VersionHeader, Age.
constexpr std::size_t kDbiAge = 8;
constexpr std::uint32_t kDbiVersionSignature = 0xFFFFFFFF;  // -1 in every DBI stream since VC 7.

[[nodiscard]] Error InvalidPdb(std::wstring what) {
  return Error::Win32(kErrorInvalidData, L"PDB: " + std::move(what));
}

// Exactly `range` of the file; `failure` when the file ends first.
[[nodiscard]] Result<std::vector<std::byte>> ReadWhole(const ReadRange& read, FileRange range,
                                                       const Error& failure) {
  Result<std::vector<std::byte>> bytes = read(range);
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  if (bytes->size() != range.size) {
    return std::unexpected(failure);
  }
  return bytes;
}

// The file range of the debug directory's first `size` bytes: inside one section's file data.
[[nodiscard]] std::optional<FileRange> DirectoryRange(const ImageHeaders& headers,
                                                      std::uint32_t size) noexcept {
  const std::uint32_t rva = headers.debug_directory.rva;
  for (const Section& section : headers.sections) {
    if (rva < section.virtual_address) {
      continue;
    }
    const std::uint32_t into = rva - section.virtual_address;
    if (into < section.raw_size && section.raw_size - into >= size) {
      return FileRange{.offset = std::uint64_t{section.raw_offset} + into, .size = size};
    }
  }
  return std::nullopt;
}

// The last component of `path`.
[[nodiscard]] std::string FileNameOf(std::string_view path) {
  const std::size_t slash = path.find_last_of("\\/");
  return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

// The RSDS record of one CodeView entry; nullopt for another record format.
[[nodiscard]] Result<std::optional<PdbReference>> ReadRecord(std::uint32_t offset,
                                                             std::uint32_t size,
                                                             std::uint64_t file_size,
                                                             const ReadRange& read) {
  if (size > kMaxCodeViewRecord) {
    return std::unexpected(BadImage(std::format(
        L"CodeView record at 0x{:X}: {} bytes, more than {}", offset, size, kMaxCodeViewRecord)));
  }
  if (offset > file_size || file_size - offset < size) {
    return std::unexpected(
        BadImage(std::format(L"CodeView record at 0x{:X}, {} bytes: outside the {}-byte file",
                             offset, size, file_size)));
  }
  const Error cut = BadImage(std::format(L"CodeView record at 0x{:X}: truncated", offset));
  const Result<std::vector<std::byte>> record =
      ReadWhole(read, {.offset = offset, .size = size}, cut);
  if (!record) {
    return std::unexpected(record.error());
  }
  const std::span<const std::byte> bytes(*record);
  if (ReadAt<std::uint32_t>(bytes, 0) != kRsdsSignature) {
    return std::optional<PdbReference>();
  }
  const std::optional<std::uint32_t> age = ReadAt<std::uint32_t>(bytes, kRsdsAge);
  if (!age || bytes.size() <= kRsdsPath) {
    return std::unexpected(cut);
  }
  const std::span<const std::byte> path = bytes.subspan(kRsdsPath);
  const auto nul = std::ranges::find(path, std::byte{0});
  if (nul == path.end()) {
    return std::unexpected(
        BadImage(std::format(L"CodeView record at 0x{:X}: no terminating NUL", offset)));
  }
  std::string text(static_cast<std::size_t>(nul - path.begin()), '\0');
  std::memcpy(text.data(), path.data(), text.size());
  PdbReference reference{.age = *age, .name = FileNameOf(text)};
  if (reference.name.empty()) {
    return std::unexpected(
        BadImage(std::format(L"CodeView record at 0x{:X}: no file name", offset)));
  }
  std::memcpy(reference.guid.data(), bytes.subspan(kRsdsGuid).data(), reference.guid.size());
  return std::optional(std::move(reference));
}

// Where to read in a block.
struct BlockPart {
  std::uint32_t block = 0;
  std::uint32_t within = 0;  // Bytes into the block.
  std::uint32_t count = 0;
};

// The MSF file's block size and count, and the file it is in.
struct Msf {
  std::uint32_t block_size = 0;
  std::uint32_t blocks = 0;
  std::uint64_t file_size = 0;
  const ReadRange* read = nullptr;

  [[nodiscard]] Result<std::vector<std::byte>> ReadBlock(BlockPart part) const {
    if (part.block >= blocks) {
      return std::unexpected(
          InvalidPdb(std::format(L"block {} past the {} blocks of the file", part.block, blocks)));
    }
    const std::uint64_t offset = (std::uint64_t{part.block} * block_size) + part.within;
    if (offset > file_size || file_size - offset < part.count) {
      return std::unexpected(
          InvalidPdb(std::format(L"block {}: outside the {}-byte file", part.block, file_size)));
    }
    return ReadWhole(*read, {.offset = offset, .size = part.count},
                     InvalidPdb(std::format(L"block {}: truncated", part.block)));
  }

  // `range` of the stream made of `stream_blocks`, block by block.
  [[nodiscard]] Result<std::vector<std::byte>> ReadStream(
      const std::vector<std::uint32_t>& stream_blocks, FileRange range) const {
    std::vector<std::byte> out;
    out.reserve(range.size);
    while (range.size > 0) {
      const std::uint64_t index = range.offset / block_size;
      if (index >= stream_blocks.size()) {
        return std::unexpected(
            InvalidPdb(std::format(L"stream read past its {} blocks", stream_blocks.size())));
      }
      const auto within = static_cast<std::uint32_t>(range.offset % block_size);
      const auto take =
          static_cast<std::uint32_t>(std::min<std::uint64_t>(range.size, block_size - within));
      const Result<std::vector<std::byte>> part =
          ReadBlock({.block = stream_blocks.at(static_cast<std::size_t>(index)),
                     .within = within,
                     .count = take});
      if (!part) {
        return std::unexpected(part.error());
      }
      out.insert(out.end(), part->begin(), part->end());
      range.offset += take;
      range.size -= take;
    }
    return out;
  }
};

[[nodiscard]] std::vector<std::uint32_t> Words(std::span<const std::byte> bytes) {
  std::vector<std::uint32_t> words(bytes.size() / sizeof(std::uint32_t));
  std::memcpy(words.data(), bytes.data(), words.size() * sizeof(std::uint32_t));
  return words;
}

[[nodiscard]] constexpr std::uint64_t BlocksOf(std::uint32_t stream_size,
                                               std::uint32_t block_size) noexcept {
  return stream_size == kNilStream ? 0 : (std::uint64_t{stream_size} + block_size - 1) / block_size;
}

// The first `count` bytes of stream `stream`.
struct StreamStart {
  std::uint32_t stream = 0;
  std::size_t count = 0;
};

// The stream directory: the block lists of the streams read.
class Directory {
 public:
  Directory(const Msf& msf, std::vector<std::uint32_t> blocks, std::uint32_t bytes)
      : msf_(&msf), blocks_(std::move(blocks)), bytes_(bytes) {}

  // The stream count and the sizes of the streams up to kDbiStream.
  [[nodiscard]] Result<void> ReadSizes() {
    const Result<std::vector<std::byte>> head = Read(0, sizeof(std::uint32_t));
    if (!head) {
      return std::unexpected(head.error());
    }
    count_ = ReadAt<std::uint32_t>(*head, 0).value_or(0);
    if (count_ <= kInfoStream || count_ > kMaxPdbStreams ||
        4 + (std::uint64_t{count_} * 4) > bytes_) {
      return std::unexpected(
          InvalidPdb(std::format(L"{} streams in a {}-byte stream directory", count_, bytes_)));
    }
    const std::uint32_t known = std::min(count_, kDbiStream + 1);
    const Result<std::vector<std::byte>> sizes = Read(4, std::uint64_t{known} * 4);
    if (!sizes) {
      return std::unexpected(sizes.error());
    }
    sizes_ = Words(*sizes);
    return {};
  }

  [[nodiscard]] bool Has(std::uint32_t stream) const noexcept {
    return stream < sizes_.size() && sizes_.at(stream) != kNilStream;
  }
  [[nodiscard]] std::uint32_t SizeOf(std::uint32_t stream) const { return sizes_.at(stream); }

  // The first `count` bytes of `stream`, which Has and whose size holds them.
  [[nodiscard]] Result<std::vector<std::byte>> ReadStreamStart(StreamStart start) const {
    const auto [stream, count] = start;
    std::uint64_t list = 4 + (std::uint64_t{count_} * 4);
    for (std::uint32_t i = 0; i < stream; ++i) {
      list += BlocksOf(sizes_.at(i), msf_->block_size) * 4;
    }
    const std::uint64_t needed = (std::uint64_t{count} + msf_->block_size - 1) / msf_->block_size;
    const Result<std::vector<std::byte>> blocks = Read(list, needed * 4);
    if (!blocks) {
      return std::unexpected(blocks.error());
    }
    return msf_->ReadStream(Words(*blocks), {.offset = 0, .size = count});
  }

 private:
  // Bytes of the directory, inside its size.
  [[nodiscard]] Result<std::vector<std::byte>> Read(std::uint64_t offset,
                                                    std::uint64_t count) const {
    if (offset > bytes_ || bytes_ - offset < count) {
      return std::unexpected(
          InvalidPdb(std::format(L"stream directory read past its {} bytes", bytes_)));
    }
    return msf_->ReadStream(blocks_, {.offset = offset, .size = count});
  }

  const Msf* msf_;
  std::vector<std::uint32_t> blocks_;
  std::uint32_t bytes_;
  std::uint32_t count_ = 0;
  std::vector<std::uint32_t> sizes_;
};

[[nodiscard]] constexpr bool ValidBlockSize(std::uint32_t size) noexcept {
  return size >= kMinBlockSize && size <= kMaxBlockSize && (size & (size - 1)) == 0;
}

}  // namespace

Result<PdbReference> ReadPdbReference(const ImageHeaders& headers, std::uint64_t file_size,
                                      const ReadRange& read) {
  const DataDirectory& debug = headers.debug_directory;
  const std::size_t entries = std::min(debug.size / kDebugEntrySize, kMaxDebugEntries);
  if (debug.rva == 0 || entries == 0) {
    return std::unexpected(Error::Win32(kErrorNotFound, L"no debug directory"));
  }
  const auto size = static_cast<std::uint32_t>(entries * kDebugEntrySize);
  const std::optional<FileRange> range = DirectoryRange(headers, size);
  if (!range || range->offset > file_size || file_size - range->offset < size) {
    return std::unexpected(
        BadImage(std::format(L"debug directory at RVA 0x{:X}: outside the file data", debug.rva)));
  }
  const Result<std::vector<std::byte>> table =
      ReadWhole(read, *range, BadImage(L"debug directory: truncated"));
  if (!table) {
    return std::unexpected(table.error());
  }
  for (std::size_t i = 0; i < entries; ++i) {
    const std::span<const std::byte> entry =
        std::span<const std::byte>(*table).subspan(i * kDebugEntrySize, kDebugEntrySize);
    const std::uint32_t type = ReadAt<std::uint32_t>(entry, kEntryType).value_or(0);
    const std::uint32_t data_size = ReadAt<std::uint32_t>(entry, kEntrySizeOfData).value_or(0);
    const std::uint32_t offset = ReadAt<std::uint32_t>(entry, kEntryPointerToRawData).value_or(0);
    // A record with no file offset is in memory only.
    if (type != kCodeViewType || offset == 0 || data_size < sizeof(std::uint32_t)) {
      continue;
    }
    Result<std::optional<PdbReference>> record = ReadRecord(offset, data_size, file_size, read);
    if (!record) {
      return std::unexpected(record.error());
    }
    if (*record) {
      return **std::move(record);
    }
  }
  return std::unexpected(Error::Win32(kErrorNotFound, L"no RSDS CodeView record"));
}

Result<PdbIdentity> ReadPdbIdentity(std::uint64_t file_size, const ReadRange& read) {
  if (file_size < kSuperblockSize) {
    return std::unexpected(InvalidPdb(std::format(L"{} bytes, no MSF superblock", file_size)));
  }
  const Result<std::vector<std::byte>> super =
      ReadWhole(read, {.offset = 0, .size = kSuperblockSize}, InvalidPdb(L"superblock: truncated"));
  if (!super) {
    return std::unexpected(super.error());
  }
  if (std::memcmp(super->data(), kMsfMagic.data(), kMsfMagic.size()) != 0) {
    return std::unexpected(InvalidPdb(L"no MSF 7.00 signature"));
  }
  const std::uint32_t block_size = ReadAt<std::uint32_t>(*super, kBlockSize).value_or(0);
  const std::uint32_t blocks = ReadAt<std::uint32_t>(*super, kNumBlocks).value_or(0);
  const std::uint32_t directory_bytes =
      ReadAt<std::uint32_t>(*super, kNumDirectoryBytes).value_or(0);
  const std::uint32_t block_map = ReadAt<std::uint32_t>(*super, kBlockMapAddr).value_or(0);
  if (!ValidBlockSize(block_size)) {
    return std::unexpected(InvalidPdb(std::format(L"block size {}", block_size)));
  }
  if (directory_bytes == 0 || directory_bytes > kMaxPdbDirectoryBytes) {
    return std::unexpected(
        InvalidPdb(std::format(L"stream directory of {} bytes", directory_bytes)));
  }
  const std::uint32_t directory_blocks = (directory_bytes + block_size - 1) / block_size;
  // The block map is one block.
  if (std::uint64_t{directory_blocks} * 4 > block_size) {
    return std::unexpected(InvalidPdb(
        std::format(L"stream directory of {} blocks: more than one block map", directory_blocks)));
  }
  const Msf msf{.block_size = block_size, .blocks = blocks, .file_size = file_size, .read = &read};
  const Result<std::vector<std::byte>> map =
      msf.ReadBlock({.block = block_map, .within = 0, .count = directory_blocks * 4});
  if (!map) {
    return std::unexpected(map.error());
  }
  Directory directory(msf, Words(*map), directory_bytes);
  if (const Result<void> sizes = directory.ReadSizes(); !sizes) {
    return std::unexpected(sizes.error());
  }
  if (!directory.Has(kInfoStream) || directory.SizeOf(kInfoStream) < kInfoHeaderSize) {
    return std::unexpected(InvalidPdb(L"info stream missing or shorter than its header"));
  }
  const Result<std::vector<std::byte>> info =
      directory.ReadStreamStart({.stream = kInfoStream, .count = kInfoHeaderSize});
  if (!info) {
    return std::unexpected(info.error());
  }
  PdbIdentity identity{.guid = {},
                       .age = ReadAt<std::uint32_t>(*info, kInfoAge).value_or(0),
                       .dbi_age = std::nullopt};
  std::memcpy(identity.guid.data(), std::span(*info).subspan(kInfoGuid).data(),
              identity.guid.size());
  if (directory.Has(kDbiStream) && directory.SizeOf(kDbiStream) >= kDbiHeaderPrefix) {
    const Result<std::vector<std::byte>> dbi =
        directory.ReadStreamStart({.stream = kDbiStream, .count = kDbiHeaderPrefix});
    if (!dbi) {
      return std::unexpected(dbi.error());
    }
    if (ReadAt<std::uint32_t>(*dbi, 0) == kDbiVersionSignature) {
      identity.dbi_age = ReadAt<std::uint32_t>(*dbi, kDbiAge);
    }
  }
  return identity;
}

bool IsPdbFor(const PdbIdentity& pdb, const PdbReference& reference) noexcept {
  return pdb.guid == reference.guid && (pdb.age == reference.age || pdb.dbi_age == reference.age);
}

}  // namespace qi::pe
