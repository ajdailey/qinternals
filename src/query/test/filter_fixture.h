#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "qi/query/filter_columns.h"
#include "qi/query/filter_rule.h"
#include "qi/query/regex.h"
#include "qi/query/row_filter.h"

namespace qi::query::test {

inline constexpr ColumnId kName = 10;
inline constexpr ColumnId kPath = 11;
inline constexpr ColumnId kPid = 12;       // Takes contains and begins with, too.
inline constexpr ColumnId kDuration = 13;  // 7 decimals.
inline constexpr ColumnId kTime = 14;
inline constexpr ColumnId kExact = 15;  // A text that takes kIs only.

[[nodiscard]] inline FilterColumns MockColumns() {
  constexpr std::uint8_t kTicks = 7;
  return FilterColumns(
      {{.id = kName, .name = L"name"},
       {.id = kPath, .name = L"path"},
       {.id = kPid,
        .name = L"pid",
        .kind = ColumnKind::kNumber,
        .relations = {Relation::kIs, Relation::kIsNot, Relation::kContains, Relation::kBeginsWith,
                      Relation::kLessThan, Relation::kMoreThan}},
       {.id = kDuration,
        .name = L"duration",
        .kind = ColumnKind::kNumber,
        .relations = kNumberRelations,
        .decimals = kTicks},
       {.id = kTime,
        .name = L"time",
        .kind = ColumnKind::kTimeOfDay,
        .relations = kNumberRelations},
       {.id = kExact, .name = L"exact", .relations = {Relation::kIs}}});
}

// ASCII letters folded to upper case; every other code unit to itself.
[[nodiscard]] inline std::shared_ptr<const CaseTable> AsciiUpper() {
  auto table = std::make_shared<CaseTable>(kCaseTableSize);
  for (std::size_t unit = 0; unit < kCaseTableSize; ++unit) {
    table->at(unit) =
        static_cast<wchar_t>(unit >= L'a' && unit <= L'z' ? unit - (L'a' - L'A') : unit);
  }
  return table;
}

// A text with its place of a refusal marked by a vertical bar, which is not part of it.
struct Marked {
  std::wstring text;
  std::size_t offset = 0;
};
[[nodiscard]] inline Marked TakeMark(std::wstring_view marked) {
  const std::size_t offset = marked.find(L'|');
  if (offset == std::wstring_view::npos) {
    throw std::invalid_argument("a refused text without its mark");
  }
  return {.text = std::wstring(marked).erase(offset, 1), .offset = offset};
}

// A row of the values it is given, which counts the reads of each column.
class MockRow final : public FilterRow {
 public:
  MockRow& With(ColumnId column, std::wstring text) {
    texts_.insert_or_assign(column, std::move(text));
    return *this;
  }
  MockRow& With(ColumnId column, std::uint64_t number) {
    numbers_.insert_or_assign(column, number);
    return With(column, std::to_wstring(number));
  }

  [[nodiscard]] std::optional<std::wstring_view> Text(ColumnId column) const override {
    ++text_reads_[column];
    const auto found = texts_.find(column);
    return found == texts_.end() ? std::nullopt : std::optional<std::wstring_view>(found->second);
  }
  [[nodiscard]] std::optional<std::uint64_t> Number(ColumnId column) const override {
    ++number_reads_[column];
    const auto found = numbers_.find(column);
    return found == numbers_.end() ? std::nullopt : std::optional(found->second);
  }

  [[nodiscard]] int TextReads(ColumnId column) const { return text_reads_[column]; }
  [[nodiscard]] int NumberReads(ColumnId column) const { return number_reads_[column]; }

 private:
  std::map<ColumnId, std::wstring> texts_;
  std::map<ColumnId, std::uint64_t> numbers_;
  mutable std::map<ColumnId, int> text_reads_;
  mutable std::map<ColumnId, int> number_reads_;
};

}  // namespace qi::query::test
