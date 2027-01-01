// The filter: the input is UTF-16LE code units in parts that a NUL ends: the box's text, the stored
// rules, then a row's name, path, number and time, of which a missing part is a missing value. Any
// text is read or refused at an offset inside it; what is read writes back to the same; and a row
// shows as the rules say when each one is tested alone.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/query/filter_columns.h"
#include "qi/query/filter_rule.h"
#include "qi/query/filter_text.h"
#include "qi/query/regex.h"
#include "qi/query/row_filter.h"

namespace qi::query::fuzz {
namespace {

constexpr ColumnId kName = 0;
constexpr ColumnId kPath = 1;
constexpr ColumnId kSize = 2;
constexpr ColumnId kTime = 3;
constexpr std::size_t kColumns = 4;
constexpr std::array<ColumnId, kColumns> kAll{kName, kPath, kSize, kTime};
// Rules past this many are not each tested alone, which keeps an input fast.
constexpr std::size_t kMostTestedAlone = 8;

[[nodiscard]] FilterColumns Columns() {
  return FilterColumns({{.id = kName, .name = L"name"},
                        {.id = kPath, .name = L"path"},
                        {.id = kSize,
                         .name = L"size",
                         .kind = ColumnKind::kNumber,
                         .relations = {Relation::kIs, Relation::kIsNot, Relation::kContains,
                                       Relation::kLessThan, Relation::kMoreThan},
                         .decimals = 3},
                        {.id = kTime,
                         .name = L"time",
                         .kind = ColumnKind::kTimeOfDay,
                         .relations = kNumberRelations}});
}

[[nodiscard]] std::shared_ptr<const CaseTable> AsciiUpper() {
  auto table = std::make_shared<CaseTable>(kCaseTableSize);
  for (std::size_t unit = 0; unit < table->size(); ++unit) {
    table->at(unit) =
        static_cast<wchar_t>(unit >= L'a' && unit <= L'z' ? unit - (L'a' - L'A') : unit);
  }
  return table;
}

void Require(bool condition) {
  if (!condition) {
    std::abort();
  }
}

// A row of the input's parts, which counts what is read of each column.
class Row final : public FilterRow {
 public:
  explicit Row(std::vector<std::optional<std::wstring>> parts) : parts_(std::move(parts)) {
    parts_.resize(kColumns);
  }
  [[nodiscard]] std::optional<std::wstring_view> Text(ColumnId column) const override {
    ++texts_.at(column);
    return parts_.at(column);
  }
  // The part's code units as one number.
  [[nodiscard]] std::optional<std::uint64_t> Number(ColumnId column) const override {
    constexpr std::uint64_t kUnits = 0x10000;
    ++numbers_.at(column);
    if (!parts_.at(column)) {
      return std::nullopt;
    }
    std::uint64_t number = 0;
    for (const wchar_t unit : *parts_.at(column)) {
      number = number * kUnits + static_cast<std::uint64_t>(unit);
    }
    return number;
  }
  // Whether no column was read twice since the last call.
  [[nodiscard]] bool ReadOnce() const {
    const auto once = [](std::size_t reads) { return reads <= 1; };
    const bool all = std::ranges::all_of(texts_, once) && std::ranges::all_of(numbers_, once);
    texts_ = {};
    numbers_ = {};
    return all;
  }

 private:
  std::vector<std::optional<std::wstring>> parts_;
  mutable std::array<std::size_t, kColumns> texts_{};
  mutable std::array<std::size_t, kColumns> numbers_{};
};

[[nodiscard]] bool Shows(const RuleSet& rules, const FilterBox& box, const Row& row) {
  static const FilterColumns kFilterColumns = Columns();
  static const std::shared_ptr<const CaseTable> kUpper = AsciiUpper();
  const auto filter = RowFilter::Make(kFilterColumns, rules, box, kAll, kUpper);
  Require(filter.has_value());
  Regex::Workspace workspace;
  const bool shows = filter->Shows(row, std::stop_token(), workspace);
  Require(row.ReadOnce());
  return shows;
}

// The rules' logic over the answer of each rule alone.
[[nodiscard]] bool ShownByRules(const RuleSet& rules, const Row& row) {
  std::array<bool, kColumns> asked{};
  std::array<bool, kColumns> matched{};
  for (FilterRule rule : rules) {
    if (!rule.enabled) {
      continue;
    }
    const bool excludes = rule.action == RuleAction::kExclude;
    rule.action = RuleAction::kInclude;
    const bool matches = Shows({rule}, std::wstring(), row);
    if (excludes) {
      if (matches) {
        return false;
      }
      continue;
    }
    asked.at(rule.column) = true;
    matched.at(rule.column) = matched.at(rule.column) || matches;
  }
  return asked == matched;
}

[[nodiscard]] std::vector<std::wstring> PartsOf(const std::uint8_t* data, std::size_t size) {
  constexpr unsigned kByteBits = 8;
  const std::span<const std::uint8_t> input(data, size);
  const std::vector<std::uint8_t> bytes(input.begin(), input.end());
  std::vector<std::wstring> parts(1);
  for (std::size_t at = 0; at + 1 < bytes.size(); at += 2) {
    const auto unit =
        static_cast<wchar_t>(bytes.at(at) | (std::uint32_t{bytes.at(at + 1)} << kByteBits));
    if (unit == L'\0') {
      parts.emplace_back();
    } else {
      parts.back().push_back(unit);
    }
  }
  return parts;
}

}  // namespace

int FilterExprOneInput(const std::uint8_t* data, std::size_t size) {
  static const FilterColumns kFilterColumns = Columns();
  const std::vector<std::wstring> parts = PartsOf(data, size);
  const std::wstring& box_text = parts.front();
  const std::wstring stored_text = parts.size() > 1 ? parts.at(1) : std::wstring();
  const Row row(parts.size() > 2
                    ? std::vector<std::optional<std::wstring>>(parts.begin() + 2, parts.end())
                    : std::vector<std::optional<std::wstring>>());

  const auto box = ParseFilterBox(kFilterColumns, box_text);
  if (box) {
    Require(ParseFilterBox(kFilterColumns, FormatFilterBox(kFilterColumns, *box)) == *box);
  } else {
    Require(box.error().offset <= box_text.size());
  }
  const auto rules = ParseStoredRules(kFilterColumns, stored_text);
  if (rules) {
    // Hand-written text can use an escape where none is needed, so it can be longer.
    const auto written = FormatStoredRules(kFilterColumns, *rules);
    Require(written && written->size() <= stored_text.size() &&
            ParseStoredRules(kFilterColumns, *written) == *rules);
  } else {
    Require(rules.error().offset <= stored_text.size());
  }

  const RuleSet set = rules.value_or(RuleSet());
  const FilterBox boxed = box.value_or(FilterBox());
  const bool shows = Shows(set, boxed, row);
  if (set.size() <= kMostTestedAlone) {
    Require(shows == (ShownByRules(set, row) && Shows({}, boxed, row)));
  }
  return 0;
}

}  // namespace qi::query::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls FilterExprOneInput.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::query::fuzz::FilterExprOneInput(data, size);
}
#endif
