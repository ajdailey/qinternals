#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>

#include "qi/query/filter_columns.h"
#include "qi/query/filter_rule.h"
#include "qi/query/regex.h"

namespace qi::query {

// A row as the filter reads it. nullopt: the row has no value in the column, which is not the same
// as an empty text.
class FilterRow {
 public:
  FilterRow() = default;
  FilterRow(const FilterRow&) = delete;
  FilterRow& operator=(const FilterRow&) = delete;
  FilterRow(FilterRow&&) = delete;
  FilterRow& operator=(FilterRow&&) = delete;
  virtual ~FilterRow() = default;

  // The text a column of any kind shows, valid until the next call of Text.
  [[nodiscard]] virtual std::optional<std::wstring_view> Text(ColumnId column) const = 0;
  // The number of a kNumber or kTimeOfDay column.
  [[nodiscard]] virtual std::optional<std::uint64_t> Number(ColumnId column) const = 0;
};

// A rule set and the filter box, ready to test rows. Immutable: threads share one, each with a
// Regex::Workspace of its own.
class RowFilter {
 public:
  // `shown` are the columns that plain text in `box` is searched in. `fold` is the upper-case table
  // (Regex::Compile). Fails as CheckRules; an error in the box has no RuleError::rule. A rule in
  // the box that is off is checked and does not count. Throws std::invalid_argument without a table
  // of kCaseTableSize entries or for an unknown shown column.
  [[nodiscard]] static std::expected<RowFilter, RuleError> Make(
      const FilterColumns& columns, const RuleSet& rules, const FilterBox& box,
      std::span<const ColumnId> shown, const std::shared_ptr<const CaseTable>& fold);

  RowFilter(const RowFilter&) = delete;
  RowFilter& operator=(const RowFilter&) = delete;
  RowFilter(RowFilter&&) noexcept;
  RowFilter& operator=(RowFilter&&) noexcept;
  ~RowFilter();

  // Whether the rules show `row` and the box matches it. Reads the text and the number of each
  // column at most once. The answer means nothing once `stop` is requested.
  [[nodiscard]] bool Shows(const FilterRow& row, const std::stop_token& stop,
                           Regex::Workspace& workspace) const;

 private:
  struct Program;
  explicit RowFilter(std::unique_ptr<const Program> program) noexcept;

  std::unique_ptr<const Program> program_;
};

}  // namespace qi::query
