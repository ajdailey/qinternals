#include "qi/query/filter_columns.h"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace qi::query {
namespace {

constexpr std::uint8_t kMaxDecimals = 9;

[[nodiscard]] bool IsNameUnit(wchar_t unit) noexcept {
  return (unit >= L'a' && unit <= L'z') || (unit >= L'0' && unit <= L'9') || unit == L'_';
}

[[nodiscard]] wchar_t AsciiLower(wchar_t unit) noexcept {
  return unit >= L'A' && unit <= L'Z' ? static_cast<wchar_t>(unit + (L'a' - L'A')) : unit;
}

[[nodiscard]] bool IsUsable(const FilterColumn& column) noexcept {
  const bool ordered =
      column.relations.Has(Relation::kLessThan) || column.relations.Has(Relation::kMoreThan);
  return column.name.size() > 1 && std::ranges::all_of(column.name, &IsNameUnit) &&
         column.decimals <= kMaxDecimals &&
         (column.decimals == 0 || column.kind == ColumnKind::kNumber) &&
         (!ordered || column.kind != ColumnKind::kText);
}

}  // namespace

FilterColumns::FilterColumns(std::vector<FilterColumn> columns) {
  columns_.reserve(columns.size());
  for (FilterColumn& column : columns) {
    if (!IsUsable(column) || Find(column.id) != nullptr || Find(column.name) != nullptr) {
      throw std::invalid_argument("FilterColumns: a column rules cannot name");
    }
    columns_.push_back(std::move(column));
  }
}

const FilterColumn* FilterColumns::Find(ColumnId id) const noexcept {
  const auto found = std::ranges::find(columns_, id, &FilterColumn::id);
  return found == columns_.end() ? nullptr : &*found;
}

const FilterColumn* FilterColumns::Find(std::wstring_view name) const noexcept {
  const auto found = std::ranges::find_if(columns_, [name](const FilterColumn& column) {
    return std::ranges::equal(column.name, name, {}, {}, &AsciiLower);
  });
  return found == columns_.end() ? nullptr : &*found;
}

}  // namespace qi::query
