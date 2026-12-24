#include "qic_parts.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "byte_fields.h"
#include "qi/common/expected.h"
#include "qi/native/compression.h"
#include "qi/native/sha256.h"
#include "qic_format.h"
#include "qic_records.h"

namespace qi::capture::test {
namespace {

[[nodiscard]] native::Sha256Digest Hash(std::span<const std::byte> bytes) {
  const Result<native::Sha256Digest> digest = native::DigestOf(bytes);
  EXPECT_TRUE(digest.has_value());
  return digest.value_or(native::Sha256Digest{});
}

}  // namespace

QicParts::QicParts(std::span<const std::byte> file) {
  detail::ByteReader trailer(file.last(detail::kTrailerBytes));
  const auto offset = trailer.Take<std::uint64_t>();
  const auto entries = trailer.Take<std::uint32_t>();
  detail::ByteReader index(file.subspan(offset, entries * detail::kIndexEntryBytes));
  const Result<native::Decompressor> decompressor = native::Decompressor::Create();
  EXPECT_TRUE(decompressor.has_value());
  for (std::uint32_t i = 0; decompressor && i < entries; ++i) {
    QicPart& part = parts_.emplace_back();
    EXPECT_TRUE(detail::TakeIndexEntry(index, part.entry));
    const std::span<const std::byte> stored = file.subspan(part.entry.offset, part.entry.stored);
    part.content.assign(stored.begin(), stored.end());
    if (part.entry.coding == detail::SectionCoding::kCompressed) {
      part.content.resize(part.entry.length);
      EXPECT_TRUE(decompressor->Decompress(stored, part.content).has_value());
    }
  }
}

std::vector<std::byte> QicParts::File(const QicFaults& faults) const {
  std::vector<std::byte> file;
  detail::ByteWriter to(file);
  std::vector<std::byte> index;
  detail::ByteWriter entries(index);
  for (std::size_t i = 0; i < parts_.size(); ++i) {
    const QicPart& part = parts_.at(i);
    detail::IndexEntry entry = part.entry;
    entry.coding = detail::SectionCoding::kStored;
    entry.offset = file.size();
    entry.stored = static_cast<std::uint32_t>(part.content.size());
    entry.length = entry.stored;
    entry.digest = Hash(part.content);
    if (faults.entry) {
      faults.entry(i, entry);
    }
    detail::PutIndexEntry(entry, entries);
    to.PutBytes(part.content);
  }
  const std::uint64_t offset = file.size();
  to.PutBytes(index);
  to.Put(offset);
  to.Put(static_cast<std::uint32_t>(parts_.size()));
  to.Put(std::uint32_t{0});
  to.PutBytes(Hash(index));
  to.PutBytes(std::as_bytes(std::span(detail::kQicEndMagic)));
  if (faults.trailer) {
    faults.trailer(std::span(file).last(detail::kTrailerBytes));
  }
  return file;
}

QicPart& QicParts::First(detail::SectionKind kind) {
  return *std::ranges::find_if(parts_,
                               [kind](const QicPart& part) { return part.entry.kind == kind; });
}

void SetBytes(std::span<std::byte> bytes, FieldAt field, std::uint64_t value) {
  constexpr unsigned kByteBits = 8;
  for (std::byte& byte : bytes.subspan(field.at, field.width)) {
    byte = static_cast<std::byte>(value);
    value >>= kByteBits;
  }
}

}  // namespace qi::capture::test
