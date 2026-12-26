#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>
#include <vector>

#include "qi/capture/event.h"
#include "qi/capture/event_segment.h"
#include "qi/capture/event_store.h"
#include "qi/capture/string_pool.h"
#include "qi/common/expected.h"
#include "qi/native/compression.h"
#include "qi/native/performance_clock.h"
#include "qic_format.h"
#include "qic_index.h"

namespace qi::capture::detail {

// Gives the content of a section: read once, compared with its hash, decompressed.
class SectionLoader {
 public:
  // `source` and `stop` outlive the object.
  SectionLoader(const QicSource& source, native::Decompressor decompressor,
                const std::stop_token& stop);

  // The content of `entry`, of ReadIndex; valid until the next call.
  [[nodiscard]] Result<std::span<const std::byte>> Load(const IndexEntry& entry);

 private:
  const QicSource* source_;
  native::Decompressor decompressor_;
  const std::stop_token* stop_;
  std::vector<std::byte> stored_;
  std::vector<std::byte> content_;
};

// What the segments read so far give.
struct LoadedRows {
  std::vector<StoredChunk> chunks{};
  std::uint64_t next = 0;     // The number of the next row.
  std::uint64_t markers = 0;  // Gap markers among the rows.
  StoreBytes retained{};
};

// Reads one segment: its tables, then its chunks, each row checked against the tables.
class QicSegmentReader {
 public:
  // The arguments outlive the object. `clock` fits (ClockFits).
  QicSegmentReader(SectionLoader& loader, const native::PerformanceClock& clock,
                   std::uint64_t retained_bytes)
      : loader_(&loader), clock_(&clock), retained_bytes_(retained_bytes) {}

  // Adds the chunks of `entries`, the segment's in the index, to `to`. ERROR_FILE_TOO_LARGE once
  // `to.retained` passes the limit.
  [[nodiscard]] Result<void> Read(std::span<const IndexEntry> entries, LoadedRows& to);

 private:
  // Adds the records of `entry` to their table.
  [[nodiscard]] Result<void> ReadTable(const IndexEntry& entry, const LoadedRows& to);
  [[nodiscard]] Result<void> ReadChunk(const IndexEntry& entry, LoadedRows& to) const;
  // Whether `ordinal` is 0 or names a string.
  [[nodiscard]] bool IsText(std::uint32_t ordinal) const noexcept {
    return ordinal < strings_.size();
  }
  // What is wrong with a row; null for nothing.
  [[nodiscard]] const wchar_t* ProblemOf(const StoredEvent& row) const;
  // ERROR_FILE_TOO_LARGE when what `to` holds, this segment, its strings_ and `more` bytes pass the
  // limit.
  [[nodiscard]] Result<void> CheckRoom(const LoadedRows& to, std::size_t more = 0) const;
  // Room in strings_ for `count` more, once CheckRoom allows it.
  [[nodiscard]] Result<void> ReserveStrings(std::size_t count, const LoadedRows& to);

  SectionLoader* loader_;
  const native::PerformanceClock* clock_;
  std::uint64_t retained_bytes_;
  std::shared_ptr<EventSegment> segment_ = std::make_shared<EventSegment>();
  std::vector<StringId> strings_{0};  // By ordinal.
};

}  // namespace qi::capture::detail
