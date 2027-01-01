#include "qi/query/row_filter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "folded_text.h"
#include "rule_value.h"

namespace qi::query {
namespace {

using detail::FoldedText;

// One column of a row, its text and its number each read when a rule first needs it.
class Cell {
 public:
  Cell(const FilterRow& row, ColumnId column) : row_(&row), column_(column) {}

  [[nodiscard]] std::optional<std::wstring_view> Text() {
    if (!text_) {
      text_ = row_->Text(column_);
    }
    return *text_;
  }
  [[nodiscard]] std::optional<std::uint64_t> Number() {
    if (!number_) {
      number_ = row_->Number(column_);
    }
    return *number_;
  }

 private:
  const FilterRow* row_;
  ColumnId column_;
  std::optional<std::optional<std::wstring_view>> text_;
  std::optional<std::optional<std::uint64_t>> number_;
};

// What the searches of one thread use.
struct Search {
  const std::stop_token* stop;
  Regex::Workspace* workspace;
};

struct Test {
  Relation relation = Relation::kIs;
  std::variant<FoldedText, std::uint64_t, Regex> operand;

  [[nodiscard]] bool Matches(Cell& cell, const Search& search) const {
    const bool negative = relation == Relation::kIsNot || relation == Relation::kDoesNotContain;
    if (const auto* const number = std::get_if<std::uint64_t>(&operand)) {
      const std::optional<std::uint64_t> value = cell.Number();
      return value ? MatchesNumber(*value, *number) : negative;
    }
    const std::optional<std::wstring_view> text = cell.Text();
    if (!text) {
      return negative;
    }
    if (const auto* const regex = std::get_if<Regex>(&operand)) {
      return regex->Search(*text, *search.stop, *search.workspace);
    }
    return MatchesText(*text, std::get<FoldedText>(operand));
  }

 private:
  [[nodiscard]] bool MatchesNumber(std::uint64_t value, std::uint64_t number) const noexcept {
    switch (relation) {
      case Relation::kIsNot:
        return value != number;
      case Relation::kLessThan:
        return value < number;
      case Relation::kMoreThan:
        return value > number;
      default:
        return value == number;
    }
  }
  [[nodiscard]] bool MatchesText(std::wstring_view text, const FoldedText& value) const {
    switch (relation) {
      case Relation::kIs:
        return value.Is(text);
      case Relation::kIsNot:
        return !value.Is(text);
      case Relation::kBeginsWith:
        return value.Begins(text);
      case Relation::kEndsWith:
        return value.Ends(text);
      case Relation::kDoesNotContain:
        return !value.IsIn(text);
      default:
        return value.IsIn(text);
    }
  }
};

// Everything that reads one column.
struct ColumnTests {
  ColumnId column = 0;
  std::vector<Test> excludes;  // One match hides the row.
  std::vector<Test> includes;  // One must match, if there are any.
  std::optional<Test> box;     // An Include rule in the box: must match too.
  bool plain = false;          // The box's plain text is searched here.

  [[nodiscard]] bool OnlyPlain() const noexcept {
    return excludes.empty() && includes.empty() && !box;
  }
  [[nodiscard]] bool Allows(Cell& cell, const Search& search) const {
    const auto matches = [&cell, &search](const Test& test) { return test.Matches(cell, search); };
    return std::ranges::none_of(excludes, matches) &&
           (includes.empty() || std::ranges::any_of(includes, matches)) && (!box || matches(*box));
  }
};

[[nodiscard]] Test TestOf(const FilterRule& rule, detail::RuleOperand operand,
                          const std::shared_ptr<const CaseTable>& fold) {
  if (const auto* const number = std::get_if<std::uint64_t>(&operand)) {
    return {.relation = rule.relation, .operand = *number};
  }
  if (auto* const regex = std::get_if<Regex>(&operand)) {
    return {.relation = rule.relation, .operand = std::move(*regex)};
  }
  return {.relation = rule.relation, .operand = FoldedText(rule.value, fold)};
}

}  // namespace

struct RowFilter::Program {
  std::vector<ColumnTests> columns;  // Those that only plain text reads stand last.
  std::optional<FoldedText> plain;

  [[nodiscard]] ColumnTests& For(ColumnId column) {
    const auto found = std::ranges::find(columns, column, &ColumnTests::column);
    if (found != columns.end()) {
      return *found;
    }
    ColumnTests& added = columns.emplace_back();
    added.column = column;
    return added;
  }
};

RowFilter::RowFilter(std::unique_ptr<const Program> program) noexcept
    : program_(std::move(program)) {}
RowFilter::RowFilter(RowFilter&&) noexcept = default;
RowFilter& RowFilter::operator=(RowFilter&&) noexcept = default;
RowFilter::~RowFilter() = default;

std::expected<RowFilter, RuleError> RowFilter::Make(const FilterColumns& columns,
                                                    const RuleSet& rules, const FilterBox& box,
                                                    std::span<const ColumnId> shown,
                                                    const std::shared_ptr<const CaseTable>& fold) {
  if (!fold || fold->size() != kCaseTableSize ||
      std::ranges::any_of(shown, [&columns](ColumnId id) { return columns.Find(id) == nullptr; })) {
    throw std::invalid_argument("RowFilter::Make: no case table, or an unknown shown column");
  }
  std::expected<std::vector<detail::RuleOperand>, RuleError> operands =
      detail::CheckedOperands(columns, rules, fold);
  if (!operands) {
    return std::unexpected(operands.error());
  }
  auto program = std::make_unique<Program>();
  for (std::size_t index = 0; index < rules.size(); ++index) {
    const FilterRule& rule = rules.at(index);
    if (rule.enabled) {
      ColumnTests& tests = program->For(rule.column);
      (rule.action == RuleAction::kExclude ? tests.excludes : tests.includes)
          .push_back(TestOf(rule, std::move(operands->at(index)), fold));
    }
  }
  if (const auto* const rule = std::get_if<FilterRule>(&box)) {
    std::expected<detail::RuleOperand, RuleError> operand =
        detail::CheckedOperand(columns, *rule, fold);
    if (!operand) {
      return std::unexpected(operand.error());
    }
    if (rule->enabled) {
      ColumnTests& tests = program->For(rule->column);
      Test test = TestOf(*rule, *std::move(operand), fold);
      if (rule->action == RuleAction::kExclude) {
        tests.excludes.push_back(std::move(test));
      } else {
        tests.box = std::move(test);
      }
    }
  } else if (const auto& text = std::get<std::wstring>(box); !text.empty()) {
    if (text.size() > kMaxValueLength) {
      return std::unexpected(
          RuleError{.problem = RuleProblem::kValueTooLong, .offset = kMaxValueLength});
    }
    program->plain.emplace(text, fold);
    for (const ColumnId column : shown) {
      program->For(column).plain = true;
    }
  }
  return RowFilter(std::move(program));
}

bool RowFilter::Shows(const FilterRow& row, const std::stop_token& stop,
                      Regex::Workspace& workspace) const {
  const Search search{.stop = &stop, .workspace = &workspace};
  const std::optional<FoldedText>& plain = program_->plain;
  bool found = !plain;
  for (const ColumnTests& tests : program_->columns) {
    if (found && tests.OnlyPlain()) {
      break;  // So are all that follow.
    }
    Cell cell(row, tests.column);
    if (!tests.Allows(cell, search)) {
      return false;
    }
    if (!found && plain && tests.plain) {
      const std::optional<std::wstring_view> text = cell.Text();
      found = text && plain->IsIn(*text);
    }
  }
  return found;
}

}  // namespace qi::query
