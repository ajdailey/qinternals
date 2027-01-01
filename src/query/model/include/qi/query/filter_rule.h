#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "qi/query/regex_error.h"

namespace qi::query {

// Limits of a rule and a rule set.
inline constexpr std::size_t kMaxRules = 128;                      // Rules that are off count too.
inline constexpr std::size_t kMaxValueLength = kMaxPatternLength;  // Code units.
inline constexpr std::size_t kMaxSetInstructions = kMaxInstructions;     // All kMatches rules.
inline constexpr std::size_t kMaxSetClasses = kMaxClasses;               // All kMatches rules.
inline constexpr std::size_t kMaxStoredLength = std::size_t{16} * 1024;  // Code units.

enum class Relation : std::uint8_t {
  kIs,
  kIsNot,
  kContains,
  kDoesNotContain,
  kBeginsWith,
  kEndsWith,
  kMatches,  // Regex.
  kLessThan,
  kMoreThan,
};
inline constexpr std::size_t kRelationCount = 9;

class RelationSet {
 public:
  constexpr RelationSet() = default;
  constexpr RelationSet(std::initializer_list<Relation> relations) {
    for (const Relation relation : relations) {
      bits_ |= Bit(relation);
    }
  }
  [[nodiscard]] constexpr bool Has(Relation relation) const noexcept {
    return (bits_ & Bit(relation)) != 0;
  }

  friend bool operator==(const RelationSet&, const RelationSet&) = default;

 private:
  [[nodiscard]] static constexpr std::uint32_t Bit(Relation relation) noexcept {
    return std::uint32_t{1} << static_cast<std::uint32_t>(relation);
  }
  std::uint32_t bits_ = 0;
};

inline constexpr RelationSet kTextRelations{
    Relation::kIs,         Relation::kIsNot,    Relation::kContains, Relation::kDoesNotContain,
    Relation::kBeginsWith, Relation::kEndsWith, Relation::kMatches};
inline constexpr RelationSet kNumberRelations{Relation::kIs, Relation::kIsNot, Relation::kLessThan,
                                              Relation::kMoreThan};

// What kIs, kIsNot, kLessThan and kMoreThan compare. The other relations read a column's text,
// whatever its kind.
enum class ColumnKind : std::uint8_t {
  kText,
  kNumber,     // An unsigned number in units of 10^-decimals.
  kTimeOfDay,  // 100 ns units since midnight.
};

using ColumnId = std::uint16_t;  // The caller's number for a column.

struct FilterColumn {
  ColumnId id = 0;
  std::wstring name;  // In the box and in the stored form, never localized.
  ColumnKind kind = ColumnKind::kText;
  RelationSet relations = kTextRelations;
  std::uint8_t decimals = 0;  // kNumber only.
};

enum class RuleAction : std::uint8_t { kInclude, kExclude };

struct FilterRule {
  ColumnId column = 0;
  Relation relation = Relation::kContains;
  std::wstring value;
  RuleAction action = RuleAction::kInclude;
  bool enabled = true;

  friend bool operator==(const FilterRule&, const FilterRule&) = default;
};
using RuleSet = std::vector<FilterRule>;

// What the filter box holds: plain text, searched in every shown column (empty: every row), or one
// rule.
using FilterBox = std::variant<std::wstring, FilterRule>;

enum class RuleProblem : std::uint8_t {
  kNoValue,             // An empty value, which only kIs and kIsNot on text take.
  kValueTooLong,        // Past kMaxValueLength.
  kRelationNotAllowed,  // The column does not have the relation.
  kBadNumber,           // Not a number, too large, or more decimals than the column has.
  kBadTime,             // Not h:mm, h:mm:ss or h:mm:ss.fffffff.
  kBadPattern,          // RuleError::pattern has the reason.
  kUnknownColumn,
  kTooManyRules,      // Past kMaxRules.
  kPatternsTooLarge,  // The set's patterns are past kMaxSetInstructions or kMaxSetClasses.
  kSetTooLarge,       // The stored form is past kMaxStoredLength.
  kBadForm,           // Stored form: a count, word or code unit the form does not have.
  kBadEscape,         // Stored form: % without four hexadecimal digits.
  kCutShort,          // Stored form: the end is missing.
};
inline constexpr std::size_t kRuleProblemCount = 13;

struct RuleError {
  RuleProblem problem = RuleProblem::kNoValue;
  // The code unit where the problem was found, in the text that was read: the box, the stored form,
  // or the rule's value when a rule was checked.
  std::size_t offset = 0;
  std::optional<std::size_t> rule{};      // The rule's index in its set.
  std::optional<RegexProblem> pattern{};  // kBadPattern.

  friend bool operator==(const RuleError&, const RuleError&) = default;
};

}  // namespace qi::query
