#pragma once

#include <algorithm>
#include <compare>
#include <cstdint>
#include <numeric>
#include <span>
#include <vector>

namespace qi::services::detail {

// The indexes of `rows` in the order `compare` gives (a std::weak_ordering of two rows), reversed
// when `descending`; stable, so equal rows keep their order either way.
template <typename Row, typename Compare>
[[nodiscard]] std::vector<std::uint32_t> SortedIndexes(std::span<const Row> rows, bool descending,
                                                       Compare compare) {
  std::vector<std::uint32_t> indexes(rows.size());
  std::ranges::iota(indexes, std::uint32_t{0});
  std::ranges::stable_sort(indexes, [&](std::uint32_t left, std::uint32_t right) {
    const std::weak_ordering compared = compare(*(rows.begin() + left), *(rows.begin() + right));
    return descending ? compared > 0 : compared < 0;
  });
  return indexes;
}

}  // namespace qi::services::detail
