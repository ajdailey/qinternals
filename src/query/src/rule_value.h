#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "qi/query/filter_columns.h"
#include "qi/query/filter_rule.h"
#include "qi/query/regex.h"

namespace qi::query::detail {

// What a rule compares with: the value's text, a number, or a pattern.
struct TextOperand {};
using RuleOperand = std::variant<TextOperand, std::uint64_t, Regex>;

// The number in `value`, for a kNumber or kTimeOfDay column.
[[nodiscard]] std::expected<std::uint64_t, RuleError> ParseNumber(const FilterColumn& column,
                                                                  std::wstring_view value);

// The checks of a rule that need no reading of its value: the column, the relation and the value's
// length.
[[nodiscard]] std::expected<void, RuleError> CheckShape(const FilterColumns& columns,
                                                        const FilterRule& rule);

// Checks a rule; a pattern is compiled over `fold`, which can be null.
[[nodiscard]] std::expected<RuleOperand, RuleError> CheckedOperand(
    const FilterColumns& columns, const FilterRule& rule,
    const std::shared_ptr<const CaseTable>& fold);

// The stored form of a set whose rules pass CheckShape, at most kMaxStoredLength long.
[[nodiscard]] std::expected<std::wstring, RuleError> StoredForm(const FilterColumns& columns,
                                                                const RuleSet& rules);

// Each rule's operand after every check of CheckRules. No value is read before the whole set passed
// StoredForm.
[[nodiscard]] std::expected<std::vector<RuleOperand>, RuleError> CheckedOperands(
    const FilterColumns& columns, const RuleSet& rules,
    const std::shared_ptr<const CaseTable>& fold);

}  // namespace qi::query::detail
