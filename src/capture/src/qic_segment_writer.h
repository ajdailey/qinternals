#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "byte_fields.h"
#include "path_name_use.h"
#include "qi/capture/event_segment.h"
#include "qi/capture/event_store.h"
#include "qi/capture/hash_index.h"
#include "qi/capture/string_pool.h"
#include "qi/common/expected.h"
#include "qic_format.h"
#include "qic_sections.h"

namespace qi::capture::detail {

// Writes the segments of a capture file. The rows, frames, modules, processes and strings get
// their ordinals in the order they are first named, so what only released rows name is left out.
class QicSegmentWriter {
 public:
  // Both outlive the object.
  QicSegmentWriter(QicSections& sections, PathNameUse& names)
      : sections_(&sections), names_(&names) {}

  // Adds the next row, whose view the caller keeps until the next Finish. A row of another
  // EventSegment than the last one's ends the segment. `row` has fitting times.
  [[nodiscard]] Result<void> Add(const EventRow& row);
  // Writes what is left of the last segment.
  [[nodiscard]] Result<void> Finish();

 private:
  // The numbers a table's rows have in the store, by their ordinals.
  class Ordinals {
   public:
    [[nodiscard]] std::uint32_t Of(std::uint32_t number);
    [[nodiscard]] const std::vector<std::uint32_t>& numbers() const noexcept { return numbers_; }

   private:
    HashIndex<std::uint32_t> index_;
    std::vector<std::uint32_t> numbers_;
  };
  struct Tables {
    Ordinals frames;
    Ordinals modules;
    Ordinals processes;
    Ordinals strings;
  };

  [[nodiscard]] std::uint32_t TextOrdinal(StringId id);
  [[nodiscard]] Result<void> WriteChunk();
  // Writes a table as sections; `put` encodes the row that has the number.
  [[nodiscard]] Result<void> WriteTable(
      SectionKind kind, const Ordinals& table,
      const std::function<void(std::uint32_t number, ByteWriter& to)>& put);

  QicSections* sections_;
  PathNameUse* names_;
  const EventSegment* segment_ = nullptr;  // Null before the first row.
  std::uint32_t number_ = 0;               // Of the segment.
  Tables tables_;
  // The chunk being filled.
  std::uint32_t count_ = 0;
  std::vector<std::byte> rows_;
  std::vector<std::byte> stacks_;

  std::vector<std::uint32_t> frames_;  // Reused from row to row.
};

}  // namespace qi::capture::detail
