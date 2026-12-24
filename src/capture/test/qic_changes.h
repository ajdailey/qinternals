// Changes to one field of a good capture file, for the reader's tests. The hashes fit afterwards.

#pragma once

#include <functional>
#include <string_view>
#include <vector>

#include "qic_format.h"
#include "qic_parts.h"

namespace qi::capture::test {

struct Change {
  const char* name;
  std::function<void(QicParts& parts, QicFaults& faults)> make;
  std::wstring_view text;  // In the reader's error.
};

// Changes the index entry of the first section of `kind`.
[[nodiscard]] std::function<void(QicParts&, QicFaults&)> ChangeEntry(
    detail::SectionKind kind, const std::function<void(detail::IndexEntry&)>& change);

// Each field of the header, the counts and the names past its limit.
[[nodiscard]] std::vector<Change> HeaderChanges();
// The index and the trailer: kinds, order, segments, places, sizes, counts and hashes.
[[nodiscard]] std::vector<Change> IndexChanges();
// Each number of a row and of a table's record that names what is not there. The file's rows are
// MockRows' from 0 on.
[[nodiscard]] std::vector<Change> RecordChanges();

}  // namespace qi::capture::test
