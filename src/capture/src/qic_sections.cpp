#include "qic_sections.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <stop_token>
#include <utility>
#include <vector>

#include "byte_fields.h"
#include "qi/capture/qic_reader.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/compression.h"
#include "qi/native/replacing_file.h"
#include "qi/native/sha256.h"
#include "qic_format.h"
#include "qic_records.h"

namespace qi::capture::detail {
namespace {

constexpr std::uint32_t kErrorFileTooLarge = 223;  // ERROR_FILE_TOO_LARGE
constexpr std::uint32_t kErrorCancelled = 1223;    // ERROR_CANCELLED

}  // namespace

QicSections::QicSections(native::ReplacingFile& file, native::Compressor compressor,
                         const std::stop_token& stop)
    : file_(&file), compressor_(std::move(compressor)), stop_(&stop), packed_(kSectionBytes) {}

Result<void> QicSections::Add(const SectionId& id, std::span<const std::byte> content) {
  if (stop_->stop_requested()) {
    return std::unexpected(Error::Win32(kErrorCancelled, L"save of the capture canceled"));
  }
  content_ += content.size();
  if (entries_.size() == kMostSections || content_ > QicLimits{}.content_bytes) {
    return std::unexpected(Error::Win32(kErrorFileTooLarge, L"save of the capture"));
  }
  IndexEntry entry{.kind = id.kind,
                   .segment = id.segment,
                   .count = id.count,
                   .offset = offset_,
                   .length = static_cast<std::uint32_t>(content.size())};
  std::span<const std::byte> stored = content;
  if (id.kind != SectionKind::kHeader) {
    // One byte less than the content: what does not fit is stored.
    const std::span<std::byte> room = std::span(packed_).first(content.size() - 1);
    const Result<std::optional<std::size_t>> packed = compressor_.Compress(content, room);
    if (!packed) {
      return std::unexpected(packed.error());
    }
    if (*packed) {
      entry.coding = SectionCoding::kCompressed;
      stored = room.first(**packed);
    }
  }
  const Result<native::Sha256Digest> digest = native::DigestOf(stored);
  if (!digest) {
    return std::unexpected(digest.error());
  }
  entry.digest = *digest;
  entry.stored = static_cast<std::uint32_t>(stored.size());
  if (Result<void> written = file_->Write(stored); !written) {
    return written;
  }
  offset_ += stored.size();
  entries_.push_back(entry);
  return {};
}

Result<void> QicSections::Finish() {
  std::vector<std::byte> index;
  index.reserve((entries_.size() * kIndexEntryBytes) + kTrailerBytes);
  ByteWriter to(index);
  for (const IndexEntry& entry : entries_) {
    PutIndexEntry(entry, to);
  }
  const Result<native::Sha256Digest> digest = native::DigestOf(index);
  if (!digest) {
    return std::unexpected(digest.error());
  }
  to.Put(offset_);
  to.Put(static_cast<std::uint32_t>(entries_.size()));
  to.Put(std::uint32_t{0});
  to.PutBytes(*digest);
  to.PutBytes(std::as_bytes(std::span(kQicEndMagic)));
  return file_->Write(index);
}

}  // namespace qi::capture::detail
