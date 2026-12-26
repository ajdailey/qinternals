#include <cstddef>
#include <cstdint>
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

// For each row of `new_rows` the index of its partner in `old_rows`, or nullopt; `paired` marks the
// partners. A program can have tens of thousands of sockets under one key: both runs are in
// creation order, so each pass walks them once.
[[nodiscard]] std::vector<std::optional<std::size_t>> PartnersOf(const KeyRun& old_rows,
                                                                 const KeyRun& new_rows,
                                                                 std::vector<bool>& paired) {
  std::vector<std::optional<std::size_t>> partner(new_rows.size);
  // Pairs the new row `n` with the first unpaired old row from `first` on that is its socket, of
  // those `in_reach` accepts; moves `first` past the paired rows.
  const auto pair = [&](std::size_t n, std::size_t& first, auto in_reach) {
    while (first < old_rows.size && paired.at(first)) {
      ++first;
    }
    for (std::size_t o = first; o < old_rows.size && in_reach(old_rows.at(o)); ++o) {
      if (!paired.at(o) && SameSocket(old_rows.at(o), new_rows.at(n))) {
        partner.at(n) = o;
        paired.at(o) = true;
        return;
      }
    }
  };
  // Equal creation times.
  std::size_t first = 0;
  for (std::size_t n = 0; n < new_rows.size; ++n) {
    const std::uint64_t created = new_rows.at(n).created;
    while (first < old_rows.size && old_rows.at(first).created < created) {
      ++first;
    }
    pair(n, first, [created](const EndpointRow& prev) { return prev.created == created; });
  }
  // One of the two times unknown (0, which is first in the order).
  first = 0;
  for (std::size_t n = 0; n < new_rows.size; ++n) {
    if (!partner.at(n)) {
      const bool unknown = new_rows.at(n).created == 0;
      pair(n, first, [unknown](const EndpointRow& prev) { return unknown || prev.created == 0; });
    }
  }
  return partner;
}

// Diffs the rows of one key.
void DiffKey(const KeyRun& old_rows, const KeyRun& new_rows, EndpointDiff& diff) {
  std::vector<bool> paired(old_rows.size, false);
  const std::vector<std::optional<std::size_t>> partner = PartnersOf(old_rows, new_rows, paired);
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
