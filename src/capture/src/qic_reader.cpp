#include "qi/capture/qic_reader.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <new>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "byte_fields.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/event_store.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/compression.h"
#include "qi/native/files.h"
#include "qi/native/open_file.h"
#include "qic_format.h"
#include "qic_index.h"
#include "qic_records.h"
#include "qic_segment_reader.h"

namespace qi::capture {
namespace {

constexpr std::uint32_t kErrorOutOfMemory = 14;  // ERROR_OUTOFMEMORY

using detail::ByteReader;
using detail::IndexEntry;

// Header, counts and names, which `take` decodes.
template <typename Take>
[[nodiscard]] Result<void> ReadOne(detail::SectionLoader& loader, const IndexEntry& entry,
                                   std::size_t skipped, const Take& take) {
  const Result<std::span<const std::byte>> content = loader.Load(entry);
  if (!content) {
    return std::unexpected(content.error());
  }
  ByteReader from(content->subspan(skipped));
  return take(from) ? Result<void>()
                    : std::unexpected(detail::CorruptSection(entry, L"a value outside its limit"));
}

// Reads every segment of `entries`, which are those between the counts and the names.
[[nodiscard]] Result<void> ReadSegments(detail::SectionLoader& loader,
                                        std::span<const IndexEntry> entries,
                                        const native::PerformanceClock& clock,
                                        const QicLimits& limits, detail::LoadedRows& rows) {
  while (!entries.empty()) {
    const auto end = std::ranges::find_if(entries, [&entries](const IndexEntry& entry) {
      return entry.segment != entries.front().segment;
    });
    const auto count = static_cast<std::size_t>(end - entries.begin());
    detail::QicSegmentReader segment(loader, clock, limits.retained_bytes);
    if (Result<void> read = segment.Read(entries.first(count), rows); !read) {
      return read;
    }
    entries = entries.subspan(count);
  }
  return {};
}

[[nodiscard]] Result<LoadedCapture> LoadFrom(const detail::QicSource& source,
                                             const QicLimits& limits, const std::stop_token& stop) {
  const Result<std::vector<IndexEntry>> index = detail::ReadIndex(source, limits.content_bytes);
  if (!index) {
    return std::unexpected(index.error());
  }
  Result<native::Decompressor> decompressor = native::Decompressor::Create();
  if (!decompressor) {
    return std::unexpected(decompressor.error());
  }
  detail::SectionLoader loader(source, *std::move(decompressor), stop);
  const std::span<const IndexEntry> entries(*index);
  LoadedCapture loaded;
  detail::RowCounts counts;
  detail::LoadedRows rows;
  const Result<void> read =
      ReadOne(loader, entries.front(), detail::kPreambleBytes,
              [&loaded](ByteReader& from) { return detail::TakeHeader(from, loaded.facts); })
          .and_then([&] {
            return ReadOne(loader, index->at(1), 0, [&](ByteReader& from) {
              return detail::TakeCounts(from, counts, loaded.facts);
            });
          })
          .and_then([&] {
            return ReadOne(loader, entries.back(), 0, [&loaded](ByteReader& from) {
              return detail::TakeNames(from, loaded.names);
            });
          })
          .and_then([&] {
            rows.next = counts.first;
            return ReadSegments(loader,
                                entries.subspan(2, entries.size() - detail::kFewestSections),
                                loaded.facts.clock, limits, rows);
          });
  if (!read) {
    return std::unexpected(read.error());
  }
  const std::uint64_t total = rows.next - counts.first;
  if (total != counts.rows) {
    return std::unexpected(detail::CorruptSection(
        index->at(1), std::format(L"{} rows instead of {}", total, counts.rows)));
  }
  loaded.events = counts.discarded + total - rows.markers;
  loaded.retained = rows.retained;
  loaded.rows = StoreView(std::make_shared<const StoreView::Catalog>(StoreView::Catalog{
      .chunks = std::move(rows.chunks), .discarded = counts.discarded, .next = counts.first}));
  return loaded;
}

[[nodiscard]] Result<LoadedCapture> LoadGuarded(const detail::QicSource& source,
                                                const QicLimits& limits,
                                                const std::stop_token& stop) {
  try {
    return LoadFrom(source, limits, stop);
  } catch (const std::bad_alloc&) {
    return std::unexpected(Error::Win32(kErrorOutOfMemory, L"load of the capture"));
  }
}

}  // namespace

Result<LoadedCapture> QicReader::Load(const std::wstring& path, const std::stop_token& stop) const {
  const Result<native::OpenFile> file =
      native::OpenFile::Open(path, native::OpenFile::Sharing::kRead);
  if (!file) {
    return std::unexpected(file.error());
  }
  const Result<std::uint64_t> size = file->Size();
  if (!size) {
    return std::unexpected(size.error());
  }
  return LoadGuarded(
      {.size = *size, .read = [&file](native::ByteRange range) { return file->Read(range); }},
      limits_, stop);
}

Result<LoadedCapture> QicReader::Load(std::span<const std::byte> file,
                                      const std::stop_token& stop) const {
  return LoadGuarded({.size = file.size(),
                      .read = [file](native::ByteRange range) -> Result<std::vector<std::byte>> {
                        const std::span<const std::byte> bytes =
                            file.subspan(static_cast<std::size_t>(range.offset),
                                         static_cast<std::size_t>(range.count));
                        return std::vector<std::byte>(bytes.begin(), bytes.end());
                      }},
                     limits_, stop);
}

}  // namespace qi::capture
