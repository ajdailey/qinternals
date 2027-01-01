#pragma once

#include <string_view>
#include <vector>

#include "qi/query/filter_rule.h"

namespace qi::query {

// The columns rules can name, checked once.
class FilterColumns {
 public:
  // Throws std::invalid_argument for a name that is not two or more of [a-z0-9_], a name or ID
  // given twice, more than 9 decimals, decimals on another kind than kNumber, or kLessThan or
  // kMoreThan on kText. One letter is refused because C:\ would read as a rule.
  explicit FilterColumns(std::vector<FilterColumn> columns);

  // Null when there is none. A name matches without regard to ASCII case.
  [[nodiscard]] const FilterColumn* Find(ColumnId id) const noexcept;
  [[nodiscard]] const FilterColumn* Find(std::wstring_view name) const noexcept;

  [[nodiscard]] const std::vector<FilterColumn>& all() const noexcept { return columns_; }

 private:
  std::vector<FilterColumn> columns_;
};

}  // namespace qi::query
