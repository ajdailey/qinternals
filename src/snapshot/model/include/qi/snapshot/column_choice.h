#pragma once

// What the lists with a column chooser share: a shown column with its width, and the two changes
// every layout makes, over any column enum.

#include <algorithm>
#include <span>
#include <vector>

namespace qi::snapshot {

// One shown column and its width in pixels at 96 DPI.
template <typename Column>
struct ShownColumnOf {
  Column column{};
  int width = 0;

  friend bool operator==(const ShownColumnOf&, const ShownColumnOf&) = default;
};
inline constexpr int kNarrowestColumn = 20;
inline constexpr int kWidestColumn = 4000;

// `columns` without its repeats, each width held between kNarrowestColumn and kWidestColumn, and
// `fixed` first at `fixed_width` when it is missing.
template <typename Column>
[[nodiscard]] std::vector<ShownColumnOf<Column>> HeldColumns(
    std::span<const ShownColumnOf<Column>> columns, Column fixed, int fixed_width) {
  std::vector<ShownColumnOf<Column>> held;
  for (const ShownColumnOf<Column>& shown : columns) {
    if (!std::ranges::contains(held, shown.column, &ShownColumnOf<Column>::column)) {
      held.push_back({.column = shown.column,
                      .width = std::clamp(shown.width, kNarrowestColumn, kWidestColumn)});
    }
  }
  if (!std::ranges::contains(held, fixed, &ShownColumnOf<Column>::column)) {
    held.insert(held.begin(), {.column = fixed, .width = fixed_width});
  }
  return held;
}

// Exactly `chosen` and `fixed` from `shown`: those shown stay where they are at their widths, the
// others join at the end in `offered` order at the width `offered` gives them. `offered` lists
// every column the list has, each at its default width.
template <typename Column>
[[nodiscard]] std::vector<ShownColumnOf<Column>> ChosenColumns(
    std::span<const ShownColumnOf<Column>> shown, std::span<const Column> chosen, Column fixed,
    std::span<const ShownColumnOf<Column>> offered) {
  std::vector<ShownColumnOf<Column>> columns;
  for (const ShownColumnOf<Column>& column : shown) {
    if (column.column == fixed || std::ranges::contains(chosen, column.column)) {
      columns.push_back(column);
    }
  }
  for (const ShownColumnOf<Column>& column : offered) {
    if (!std::ranges::contains(shown, column.column, &ShownColumnOf<Column>::column) &&
        std::ranges::contains(chosen, column.column)) {
      columns.push_back(column);
    }
  }
  return columns;
}

}  // namespace qi::snapshot
