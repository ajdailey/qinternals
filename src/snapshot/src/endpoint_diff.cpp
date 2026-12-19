#include <cstddef>
#include <optional>
#include <vector>

#include "qi/snapshot/endpoint_snapshot.h"

namespace qi::snapshot {
namespace {

// The rows of one key in a snapshot: `size` rows from `first`, in creation order.
struct KeyRun {
  const std::vector<EndpointRow>* rows = nullptr;
  std::size_t first = 0;
  std::size_t size = 0;

  [[nodiscard]] const EndpointRow& at(std::size_t i) const { return rows->at(first + i); }
};

// The run of `rows` from `first` under `key`; empty when the row at `first` has another key.
[[nodiscard]] KeyRun RunAt(const std::vector<EndpointRow>& rows, std::size_t first,
                           const EndpointKey& key) {
  KeyRun run{.rows = &rows, .first = first, .size = 0};
  while (first + run.size < rows.size() && KeyOf(rows.at(first + run.size)) == key) {
    ++run.size;
  }
  return run;
}

// Diffs the rows of one key.
void DiffKey(const KeyRun& old_rows, const KeyRun& new_rows, EndpointDiff& diff) {
  std::vector<std::optional<std::size_t>> partner(new_rows.size);  // Index into old_rows.
  std::vector<bool> paired(old_rows.size, false);
  const auto pair_by = [&](auto same) {
    for (std::size_t n = 0; n < new_rows.size; ++n) {
      for (std::size_t o = 0; o < old_rows.size && !partner.at(n); ++o) {
        if (!paired.at(o) && same(old_rows.at(o), new_rows.at(n))) {
          partner.at(n) = o;
          paired.at(o) = true;
        }
      }
    }
  };
  pair_by([](const EndpointRow& prev, const EndpointRow& next) {
    return prev.created == next.created && SameSocket(prev, next);
  });
  pair_by(SameSocket);
  for (std::size_t o = 0; o < old_rows.size; ++o) {
    if (!paired.at(o)) {
      diff.closed.push_back(IdOf(old_rows.at(o)));
    }
  }
  for (std::size_t n = 0; n < new_rows.size; ++n) {
    const EndpointRow& next = new_rows.at(n);
    if (!partner.at(n)) {
      diff.added.push_back(IdOf(next));
    } else if (next.protocol == Protocol::kTcp && old_rows.at(*partner.at(n)).state != next.state) {
      diff.changed.push_back(IdOf(next));
    }
  }
}

}  // namespace

EndpointDiff Diff(const EndpointSnapshot& prev, const EndpointSnapshot& next) {
  EndpointDiff diff;
  std::size_t old_row = 0;
  std::size_t new_row = 0;
  // Both lists are sorted by IdOf: one merge pass meets each key's rows on both sides together.
  while (old_row < prev.rows.size() || new_row < next.rows.size()) {
    const bool old_first =
        new_row == next.rows.size() ||
        (old_row < prev.rows.size() && KeyOf(prev.rows.at(old_row)) < KeyOf(next.rows.at(new_row)));
    const EndpointRow& row = old_first ? prev.rows.at(old_row) : next.rows.at(new_row);
    const EndpointKey key = KeyOf(row);
    const KeyRun old_rows = RunAt(prev.rows, old_row, key);
    const KeyRun new_rows = RunAt(next.rows, new_row, key);
    // A key's rows share one table, which counts only when read in both snapshots.
    const EndpointFamily family = FamilyOf(row);
    if (!prev.Failed(family) && !next.Failed(family)) {
      DiffKey(old_rows, new_rows, diff);
    }
    old_row += old_rows.size;
    new_row += new_rows.size;
  }
  return diff;
}

}  // namespace qi::snapshot
