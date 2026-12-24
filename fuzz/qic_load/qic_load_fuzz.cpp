// The capture file reader and one CSV pass over what it loads. Any input ends with a loaded
// capture whose rows name only what their segment has, or with one of the reader's errors, without
// a crash or a read outside the input.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "byte_fields.h"
#include "csv_rows.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/csv_exporter.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/capture/qic_reader.h"
#include "qi/common/expected.h"
#include "qi/native/sha256.h"
#include "qic_format.h"
#include "qic_load_input.h"
#include "qic_records.h"

namespace qi::capture::fuzz {
namespace {

constexpr QicLimits kLimits{.content_bytes = std::uint64_t{32} << 20,
                            .retained_bytes = std::uint64_t{64} << 20};
constexpr std::size_t kMostCsvBytes = std::size_t{16} << 20;

// Puts the hash of `bytes` at `to`.
void Seal(std::span<const std::byte> bytes, std::span<std::byte> to) {
  if (const Result<native::Sha256Digest> digest = native::DigestOf(bytes)) {
    std::ranges::copy(*digest, to.begin());
  }
}

void LoadOnce(std::span<const std::byte> file) {
  const Result<LoadedCapture> loaded = QicReader(kLimits).Load(file, std::stop_token());
  if (!loaded) {
    return;
  }
  const StoreView& rows = loaded->rows;
  detail::CsvRows lines({.clock = loaded->facts.clock,
                         .offset_minutes = loaded->facts.offset_minutes,
                         .stacks = loaded->facts.stacks});
  std::string line;
  std::size_t written = 0;
  std::uint64_t events = loaded->rows.discarded();
  for (std::uint64_t number = rows.first(); number < rows.end(); ++number) {
    const std::optional<EventRow> row = rows.At(number);
    if (!row || (row->event().path != 0) == row->Path().empty() ||
        (row->event().detail != 0) == row->Detail().empty()) {
      std::abort();
    }
    events += row->event().kind == EventKind::kDropped ? 0U : 1U;
    if (written < kMostCsvBytes) {
      line.clear();
      lines.Append(*row, line);
      written += line.size();
    }
  }
  if (events != loaded->events) {
    std::abort();
  }
}

}  // namespace

std::vector<std::byte> Resealed(std::span<const std::byte> file) {
  std::vector<std::byte> bytes(file.begin(), file.end());
  if (bytes.size() < detail::kTrailerBytes) {
    return bytes;
  }
  const std::span<std::byte> all(bytes);
  const std::span<std::byte> trailer = all.last(detail::kTrailerBytes);
  detail::ByteReader from(trailer);
  const auto offset = from.Take<std::uint64_t>();
  const auto entries = from.Take<std::uint32_t>();
  const std::size_t end = bytes.size() - detail::kTrailerBytes;
  if (offset > end || entries > (end - offset) / detail::kIndexEntryBytes) {
    return bytes;
  }
  const std::span<std::byte> index =
      all.subspan(static_cast<std::size_t>(offset), entries * detail::kIndexEntryBytes);
  for (std::size_t i = 0; i < entries; ++i) {
    const std::span<std::byte> slot =
        index.subspan(i * detail::kIndexEntryBytes, detail::kIndexEntryBytes);
    detail::ByteReader fields(slot);
    detail::IndexEntry entry;
    if (detail::TakeIndexEntry(fields, entry) && entry.offset <= offset &&
        entry.stored <= offset - entry.offset) {
      Seal(all.subspan(static_cast<std::size_t>(entry.offset), entry.stored),
           slot.last(native::kSha256Bytes));
    }
  }
  constexpr std::size_t kIndexHashAt = 16;
  Seal(index, trailer.subspan(kIndexHashAt, native::kSha256Bytes));
  return bytes;
}

int QicLoadOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::byte> file = std::as_bytes(std::span(data, size));
  LoadOnce(file);
  LoadOnce(Resealed(file));
  return 0;
}

}  // namespace qi::capture::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls QicLoadOneInput.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::capture::fuzz::QicLoadOneInput(data, size);
}
#endif
