#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include "qi/query/filter_columns.h"
#include "qi/query/filter_rule.h"

namespace qi::query {

// Checks a rule as the Rules dialog has it; an error's offset is in the value.
[[nodiscard]] std::expected<void, RuleError> CheckRule(const FilterColumns& columns,
                                                       const FilterRule& rule);
// Checks each rule, those that are off too, and the set's limits. A set that passes can be stored
// and evaluated.
[[nodiscard]] std::expected<void, RuleError> CheckRules(const FilterColumns& columns,
                                                        const RuleSet& rules);

// The rule value that `number` parses back from in `column`, a kNumber or kTimeOfDay one: "1.5",
// "14:22:01.5". Throws std::invalid_argument for a time of 24 hours or more.
[[nodiscard]] std::wstring NumberText(const FilterColumn& column, std::uint64_t number);

// The filter box: a rule when `text` starts with a column's name and a colon, after an optional
// minus sign that makes it an Exclude rule; else plain text. Plain text that starts with a space
// loses it when a rule follows its spaces. The README has the signs of the relations. The error's
// offset is in `text`.
[[nodiscard]] std::expected<FilterBox, RuleError> ParseFilterBox(const FilterColumns& columns,
                                                                 std::wstring_view text);
// The text ParseFilterBox reads as `box`; FilterRule::enabled is left out. Throws
// std::invalid_argument for a rule on a column that `columns` does not have.
[[nodiscard]] std::wstring FormatFilterBox(const FilterColumns& columns, const FilterBox& box);

// The one-line form of a rule set for qinternals.conf: no line break, no unpaired surrogate. Fails
// as CheckRules.
[[nodiscard]] std::expected<std::wstring, RuleError> FormatStoredRules(const FilterColumns& columns,
                                                                       const RuleSet& rules);
// Every rule of `text`, or an error with its offset in `text`: never a part of the rules.
[[nodiscard]] std::expected<RuleSet, RuleError> ParseStoredRules(const FilterColumns& columns,
                                                                 std::wstring_view text);

}  // namespace qi::query
