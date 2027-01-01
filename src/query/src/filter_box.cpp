#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

#include "qi/query/filter_text.h"
#include "rule_value.h"

namespace qi::query {
namespace {

struct Sign {
  std::wstring_view text;
  Relation relation;
};
// A sign that starts with another one stands before it.
constexpr std::array<Sign, 9> kSigns{{{.text = L"!=", .relation = Relation::kIsNot},
                                      {.text = L"!*", .relation = Relation::kDoesNotContain},
                                      {.text = L"=", .relation = Relation::kIs},
                                      {.text = L"*", .relation = Relation::kContains},
                                      {.text = L"^", .relation = Relation::kBeginsWith},
                                      {.text = L"$", .relation = Relation::kEndsWith},
                                      {.text = L"~", .relation = Relation::kMatches},
                                      {.text = L"<", .relation = Relation::kLessThan},
                                      {.text = L">", .relation = Relation::kMoreThan}}};

// The relation of a value without a sign, and of one after "!".
[[nodiscard]] Relation Unsigned(const FilterColumn& column) noexcept {
  return column.kind == ColumnKind::kText ? Relation::kContains : Relation::kIs;
}
[[nodiscard]] Relation Negated(const FilterColumn& column) noexcept {
  return column.kind == ColumnKind::kText ? Relation::kDoesNotContain : Relation::kIsNot;
}

// Where a rule's column name starts and ends in a text; null when the text is no rule.
struct RuleHead {
  const FilterColumn* column = nullptr;
  RuleAction action = RuleAction::kInclude;
  std::size_t size = 0;  // Up to and with the colon.
};

[[nodiscard]] RuleHead HeadOf(const FilterColumns& columns, std::wstring_view text) {
  const bool exclude = text.starts_with(L'-');
  const std::size_t colon = text.find(L':');
  if (colon == std::wstring_view::npos) {
    return {};
  }
  const std::size_t start = exclude ? 1 : 0;
  return {.column = columns.Find(text.substr(start, colon - start)),
          .action = exclude ? RuleAction::kExclude : RuleAction::kInclude,
          .size = colon + 1};
}

// Whether `text` reads as a rule once its leading spaces are gone. Such plain text has one space
// more in the box than it has itself.
[[nodiscard]] bool IsRuleAfterSpaces(const FilterColumns& columns, std::wstring_view text) {
  const std::size_t start = std::min(text.find_first_not_of(L' '), text.size());
  return HeadOf(columns, text.substr(start)).column != nullptr;
}

[[nodiscard]] FilterRule RuleAfter(const RuleHead& head, std::wstring_view rest) {
  FilterRule rule{.column = head.column->id, .value = {}, .action = head.action};
  const auto sign = std::ranges::find_if(
      kSigns, [rest](const Sign& candidate) { return rest.starts_with(candidate.text); });
  if (sign != kSigns.end()) {
    rule.relation = sign->relation;
    rule.value = rest.substr(sign->text.size());
  } else if (rest.starts_with(L'!')) {
    rule.relation = Negated(*head.column);
    rule.value = rest.substr(1);
  } else {
    rule.relation = Unsigned(*head.column);
    rule.value = rest.substr(std::min(rest.find_first_not_of(L' '), rest.size()));
  }
  return rule;
}

[[nodiscard]] std::wstring_view SignOf(Relation relation) {
  return std::ranges::find(kSigns, relation, &Sign::relation)->text;
}

[[nodiscard]] std::wstring FormatRule(const FilterColumns& columns, const FilterRule& rule) {
  const FilterColumn* const column = columns.Find(rule.column);
  if (column == nullptr) {
    throw std::invalid_argument("FormatFilterBox: a rule on an unknown column");
  }
  const RuleHead head{.column = column, .action = rule.action};
  std::wstring text = rule.action == RuleAction::kExclude ? L"-" : L"";
  text.append(column->name).append(L":");
  // The short form, unless the value's start would read as a sign or a space to skip.
  if (rule.relation == Unsigned(*column) && RuleAfter(head, rule.value).relation == rule.relation &&
      RuleAfter(head, rule.value).value == rule.value) {
    return text.append(rule.value);
  }
  const std::wstring negated = L"!" + rule.value;
  if (rule.relation == Negated(*column) && RuleAfter(head, negated).value == rule.value) {
    return text.append(negated);
  }
  return text.append(SignOf(rule.relation)).append(rule.value);
}

}  // namespace

std::expected<FilterBox, RuleError> ParseFilterBox(const FilterColumns& columns,
                                                   std::wstring_view text) {
  const RuleHead head = HeadOf(columns, text);
  if (head.column == nullptr) {
    const std::size_t start = IsRuleAfterSpaces(columns, text) ? 1 : 0;
    if (text.size() - start > kMaxValueLength) {
      return std::unexpected(
          RuleError{.problem = RuleProblem::kValueTooLong, .offset = start + kMaxValueLength});
    }
    return std::wstring(text.substr(start));
  }
  FilterRule rule = RuleAfter(head, text.substr(head.size));
  const auto operand = detail::CheckedOperand(columns, rule, nullptr);
  if (!operand) {
    RuleError error = operand.error();
    // The value is the end of the text; a relation's error is at its sign.
    error.offset += error.problem == RuleProblem::kRelationNotAllowed
                        ? head.size
                        : text.size() - rule.value.size();
    return std::unexpected(error);
  }
  return rule;
}

std::wstring FormatFilterBox(const FilterColumns& columns, const FilterBox& box) {
  if (const auto* const rule = std::get_if<FilterRule>(&box)) {
    return FormatRule(columns, *rule);
  }
  const auto& text = std::get<std::wstring>(box);
  return IsRuleAfterSpaces(columns, text) ? L" " + text : text;
}

}  // namespace qi::query
