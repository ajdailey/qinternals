// The checks of columns, rules and rule sets: each refusal with its offset, and each limit at its
// edge and one past it.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "filter_fixture.h"
#include "qi/query/filter_columns.h"
#include "qi/query/filter_rule.h"
#include "qi/query/filter_text.h"
#include "qi/query/regex_error.h"

namespace qi::query {
namespace {

using test::kDuration;
using test::kExact;
using test::kName;
using test::kPath;
using test::kPid;
using test::kTime;

// The refusal of one rule; nullopt when it passes.
[[nodiscard]] std::optional<RuleError> Refusal(ColumnId column, Relation relation,
                                               std::wstring value) {
  const auto checked = CheckRule(
      test::MockColumns(), {.column = column, .relation = relation, .value = std::move(value)});
  return checked ? std::nullopt : std::optional(checked.error());
}

[[nodiscard]] std::optional<RuleError> Refusal(const RuleSet& rules) {
  const auto checked = CheckRules(test::MockColumns(), rules);
  return checked ? std::nullopt : std::optional(checked.error());
}

[[nodiscard]] RuleError At(RuleProblem problem, std::size_t offset) {
  return {.problem = problem, .offset = offset};
}

// `marked` has a bar at the offset of its refusal.
void ExpectRefused(ColumnId column, Relation relation, std::wstring_view marked,
                   RuleProblem problem) {
  const auto [value, offset] = test::TakeMark(marked);
  EXPECT_EQ(Refusal(column, relation, value), At(problem, offset)) << value;
}

TEST(FilterColumnsTest, FindsByIdAndByNameWithoutCase) {
  const FilterColumns columns = test::MockColumns();
  ASSERT_NE(columns.Find(kPath), nullptr);
  EXPECT_EQ(columns.Find(kPath)->name, L"path");
  EXPECT_EQ(columns.Find(L"PaTh"), columns.Find(kPath));
  EXPECT_EQ(columns.Find(L"pat"), nullptr);
  EXPECT_EQ(columns.Find(ColumnId{0}), nullptr);
}

TEST(FilterColumnsTest, RefusesColumnsRulesCannotName) {
  constexpr std::uint8_t kTooManyDecimals = 10;
  const auto refuses = [](std::vector<FilterColumn> columns) {
    EXPECT_THROW([[maybe_unused]] const FilterColumns refused(std::move(columns)),
                 std::invalid_argument);
  };
  refuses({{.name = L""}});
  refuses({{.name = L"c"}});  // C:\ would read as a rule.
  refuses({{.name = L"Path"}});
  refuses({{.name = L"my path"}});
  refuses({{.id = 1, .name = L"path"}, {.id = 2, .name = L"path"}});
  refuses({{.id = 1, .name = L"path"}, {.id = 1, .name = L"name"}});
  refuses({{.name = L"path", .relations = {Relation::kLessThan}}});
  refuses({{.name = L"path", .decimals = 1}});
  refuses({{.name = L"size", .kind = ColumnKind::kNumber, .decimals = kTooManyDecimals}});
}

TEST(FilterRulesTest, OnlyIsAndIsNotOnTextTakeAnEmptyValue) {
  EXPECT_EQ(Refusal(kPath, Relation::kIs, L""), std::nullopt);
  EXPECT_EQ(Refusal(kPath, Relation::kIsNot, L""), std::nullopt);
  for (const Relation relation : {Relation::kContains, Relation::kDoesNotContain,
                                  Relation::kBeginsWith, Relation::kEndsWith, Relation::kMatches}) {
    EXPECT_EQ(Refusal(kPath, relation, L""), At(RuleProblem::kNoValue, 0));
  }
  for (const Relation relation :
       {Relation::kIs, Relation::kIsNot, Relation::kLessThan, Relation::kMoreThan}) {
    EXPECT_EQ(Refusal(kPid, relation, L""), At(RuleProblem::kNoValue, 0));
  }
}

TEST(FilterRulesTest, AValueHasALengthLimit) {
  EXPECT_EQ(Refusal(kPath, Relation::kContains, std::wstring(kMaxValueLength, L'a')), std::nullopt);
  EXPECT_EQ(Refusal(kPath, Relation::kContains, std::wstring(kMaxValueLength + 1, L'a')),
            At(RuleProblem::kValueTooLong, kMaxValueLength));
}

TEST(FilterRulesTest, AColumnTakesItsRelationsOnly) {
  EXPECT_EQ(Refusal(kExact, Relation::kIs, L"a"), std::nullopt);
  EXPECT_EQ(Refusal(kExact, Relation::kContains, L"a"), At(RuleProblem::kRelationNotAllowed, 0));
  EXPECT_EQ(Refusal(kPath, Relation::kLessThan, L"1"), At(RuleProblem::kRelationNotAllowed, 0));
  EXPECT_EQ(Refusal(kDuration, Relation::kMatches, L"1"), At(RuleProblem::kRelationNotAllowed, 0));
  EXPECT_EQ(Refusal(0, Relation::kIs, L"a"), At(RuleProblem::kUnknownColumn, 0));
}

TEST(FilterRulesTest, NumbersAreCheckedWithTheirOffset) {
  for (const wchar_t* const value : {L"0", L" 42 ", L"0x1F", L"0XfF", L"18446744073709551615"}) {
    EXPECT_EQ(Refusal(kPid, Relation::kIs, value), std::nullopt) << value;
  }
  ExpectRefused(kPid, Relation::kIs, L"|abc", RuleProblem::kBadNumber);
  ExpectRefused(kPid, Relation::kIs, L"|   ", RuleProblem::kBadNumber);
  ExpectRefused(kPid, Relation::kIs, L"|-1", RuleProblem::kBadNumber);
  ExpectRefused(kPid, Relation::kIs, L"12|a", RuleProblem::kBadNumber);
  ExpectRefused(kPid, Relation::kIs, L"4|,096", RuleProblem::kBadNumber);
  ExpectRefused(kPid, Relation::kIs, L"0x|", RuleProblem::kBadNumber);
  ExpectRefused(kPid, Relation::kIs, L"1|.5", RuleProblem::kBadNumber);
  ExpectRefused(kPid, Relation::kIs, L"1844674407370955161|6", RuleProblem::kBadNumber);
  EXPECT_EQ(Refusal(kDuration, Relation::kMoreThan, L"0.0000021"), std::nullopt);
  ExpectRefused(kDuration, Relation::kMoreThan, L"0.0000021|1", RuleProblem::kBadNumber);
  ExpectRefused(kDuration, Relation::kMoreThan, L"1.|", RuleProblem::kBadNumber);
  ExpectRefused(kDuration, Relation::kMoreThan, L"|.5", RuleProblem::kBadNumber);
  ExpectRefused(kDuration, Relation::kMoreThan, L"0|x1", RuleProblem::kBadNumber);
  EXPECT_EQ(Refusal(kDuration, Relation::kMoreThan, L"1844674407370"), std::nullopt);
  ExpectRefused(kDuration, Relation::kMoreThan, L"1844674407371|", RuleProblem::kBadNumber);
}

TEST(FilterRulesTest, TimesAreCheckedWithTheirOffset) {
  for (const wchar_t* const value : {L"0:00", L"23:59:59.9999999", L" 9:05:07 ", L"14:22"}) {
    EXPECT_EQ(Refusal(kTime, Relation::kLessThan, value), std::nullopt) << value;
  }
  ExpectRefused(kTime, Relation::kLessThan, L"|24:00", RuleProblem::kBadTime);
  ExpectRefused(kTime, Relation::kLessThan, L"14|", RuleProblem::kBadTime);
  ExpectRefused(kTime, Relation::kLessThan, L"12|3:00", RuleProblem::kBadTime);
  ExpectRefused(kTime, Relation::kLessThan, L"14:2|", RuleProblem::kBadTime);
  ExpectRefused(kTime, Relation::kLessThan, L"14:|60", RuleProblem::kBadTime);
  ExpectRefused(kTime, Relation::kLessThan, L"14:22:|60", RuleProblem::kBadTime);
  ExpectRefused(kTime, Relation::kLessThan, L"14:22|.5", RuleProblem::kBadTime);
  ExpectRefused(kTime, Relation::kLessThan, L"14:22:01.1234567|8", RuleProblem::kBadTime);
  ExpectRefused(kTime, Relation::kLessThan, L"14:22:01| PM", RuleProblem::kBadTime);
}

TEST(FilterRulesTest, ABadPatternHasItsReasonAndOffset) {
  EXPECT_EQ(Refusal(kPath, Relation::kMatches, L"ab)"),
            (RuleError{.problem = RuleProblem::kBadPattern,
                       .offset = 2,
                       .pattern = RegexProblem::kUnbalancedParenthesis}));
}

TEST(FilterRulesTest, ASetHasARuleLimitThatCountsRulesThatAreOff) {
  RuleSet rules(kMaxRules, {.column = kName, .value = L"a", .enabled = false});
  EXPECT_EQ(Refusal(rules), std::nullopt);
  rules.push_back(rules.front());
  EXPECT_EQ(Refusal(rules), (RuleError{.problem = RuleProblem::kTooManyRules, .rule = kMaxRules}));
}

TEST(FilterRulesTest, ASetNamesTheRuleAtFault) {
  EXPECT_EQ(Refusal(RuleSet{{.column = kName, .value = L"a"},
                            {.column = kPid, .relation = Relation::kIs, .value = L"4x"}}),
            (RuleError{.problem = RuleProblem::kBadNumber, .offset = 1, .rule = 1}));
}

// The patterns of a set share the limit of one pattern. A literal takes one instruction a code unit
// and the pattern one more.
TEST(FilterRulesTest, ThePatternsOfASetShareOneLimit) {
  constexpr std::size_t kUnits = 1023;
  const FilterRule rule{
      .column = kPath, .relation = Relation::kMatches, .value = std::wstring(kUnits, L'a')};
  RuleSet rules(kMaxSetInstructions / (kUnits + 1), rule);
  EXPECT_EQ(Refusal(rules), std::nullopt);
  // One instruction: the end.
  rules.push_back({.column = kPath, .relation = Relation::kMatches, .value = L"a{0}"});
  EXPECT_EQ(Refusal(rules), (RuleError{.problem = RuleProblem::kPatternsTooLarge, .rule = 4}));
}

// {0} takes a class's instructions away and keeps the class.
TEST(FilterRulesTest, TheClassesOfASetShareOneLimit) {
  const auto classes = [](std::size_t count) {
    std::wstring pattern = L"(";
    for (; count > 0; --count) {
      pattern += L"\\d";
    }
    return FilterRule{.column = kPath, .relation = Relation::kMatches, .value = pattern + L"){0}"};
  };
  RuleSet rules{classes(kMaxSetClasses - 1), classes(1)};
  EXPECT_EQ(Refusal(rules), std::nullopt);
  rules.push_back(classes(1));
  EXPECT_EQ(Refusal(rules), (RuleError{.problem = RuleProblem::kPatternsTooLarge, .rule = 2}));
}

// The first rule's pattern is not reached: a set that is too long costs no compiling.
TEST(FilterRulesTest, TheStoredLengthIsCheckedBeforeAnyPattern) {
  constexpr std::size_t kLongRules = 16;
  RuleSet rules{{.column = kPath, .relation = Relation::kMatches, .value = L"("}};
  rules.resize(kLongRules + 1, {.column = kPath, .value = std::wstring(kMaxValueLength, L'a')});
  EXPECT_EQ(Refusal(rules), (RuleError{.problem = RuleProblem::kSetTooLarge, .rule = kLongRules}));
}

// 15 rules of 1,050 stored code units, and one that fills the rest of the limit.
TEST(FilterRulesTest, ASetHasAStoredLengthLimit) {
  constexpr std::size_t kLongRules = 15;
  RuleSet rules(kLongRules, {.column = kPath, .value = std::wstring(kMaxValueLength, L'a')});
  const auto stored = FormatStoredRules(test::MockColumns(), rules);
  ASSERT_TRUE(stored);
  const std::size_t head = std::wstring(L"on include path contains ;").size();
  const std::size_t rest = kMaxStoredLength - stored->size() - head;
  ASSERT_LT(rest, kMaxValueLength);
  rules.push_back({.column = kPath, .value = std::wstring(rest, L'a')});
  const auto full = FormatStoredRules(test::MockColumns(), rules);
  ASSERT_TRUE(full);
  EXPECT_EQ(full->size(), kMaxStoredLength);
  EXPECT_TRUE(ParseStoredRules(test::MockColumns(), *full));
  rules.back().value.push_back(L'a');
  EXPECT_EQ(Refusal(rules), (RuleError{.problem = RuleProblem::kSetTooLarge, .rule = kLongRules}));
}

TEST(FilterRulesTest, ANumbersTextReadsBackAsTheNumber) {
  const FilterColumns columns = test::MockColumns();
  const auto text = [&columns](ColumnId id, std::uint64_t number) {
    return NumberText(*columns.Find(id), number);
  };
  EXPECT_EQ(text(kPid, 4096), L"4096");
  EXPECT_EQ(text(kPid, std::numeric_limits<std::uint64_t>::max()), L"18446744073709551615");
  EXPECT_EQ(text(kDuration, 21), L"0.0000021");
  EXPECT_EQ(text(kDuration, 15'000'000), L"1.5");
  EXPECT_EQ(text(kDuration, 20'000'000), L"2");
  EXPECT_EQ(text(kTime, 0), L"00:00:00");
  EXPECT_EQ(text(kTime, 517'215'000'000), L"14:22:01.5");
  EXPECT_EQ(text(kTime, 863'999'999'999), L"23:59:59.9999999");
}

TEST(FilterRulesTest, ATimePastTheDayHasNoText) {
  constexpr std::uint64_t kDay = 864'000'000'000;
  const FilterColumns columns = test::MockColumns();
  EXPECT_THROW([[maybe_unused]] const auto refused = NumberText(*columns.Find(kTime), kDay),
               std::invalid_argument);
}

}  // namespace
}  // namespace qi::query
