// The filter box: each sign of a relation, what is plain text, each refusal at its offset, and the
// text of a box read back as the same box.

#include <gtest/gtest.h>

#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "filter_fixture.h"
#include "qi/query/filter_rule.h"
#include "qi/query/filter_text.h"
#include "qi/query/regex_error.h"

namespace qi::query {
namespace {

using test::kDuration;
using test::kExact;
using test::kPath;
using test::kPid;
using test::kTime;

void ExpectBox(std::wstring_view text, const FilterBox& box) {
  const auto parsed = ParseFilterBox(test::MockColumns(), text);
  ASSERT_TRUE(parsed) << std::wstring(text);
  EXPECT_EQ(*parsed, box) << std::wstring(text);
}

void ExpectRefused(std::wstring_view text, const RuleError& error) {
  const auto parsed = ParseFilterBox(test::MockColumns(), text);
  ASSERT_FALSE(parsed) << std::wstring(text);
  EXPECT_EQ(parsed.error(), error) << std::wstring(text);
}

// `marked` has a bar at the offset of its refusal, which `error` leaves out.
void ExpectRefusedAtMark(std::wstring_view marked, RuleError error) {
  const auto [text, offset] = test::TakeMark(marked);
  error.offset = offset;
  ExpectRefused(text, error);
}

[[nodiscard]] FilterRule Rule(ColumnId column, Relation relation, std::wstring_view value) {
  return {.column = column, .relation = relation, .value = std::wstring(value)};
}

TEST(FilterBoxTest, EachSignIsARelation) {
  ExpectBox(L"path:temp", Rule(kPath, Relation::kContains, L"temp"));
  ExpectBox(L"path:*temp", Rule(kPath, Relation::kContains, L"temp"));
  ExpectBox(L"path:!temp", Rule(kPath, Relation::kDoesNotContain, L"temp"));
  ExpectBox(L"path:!*temp", Rule(kPath, Relation::kDoesNotContain, L"temp"));
  ExpectBox(L"path:=C:\\a.txt", Rule(kPath, Relation::kIs, L"C:\\a.txt"));
  ExpectBox(L"path:!=C:\\a.txt", Rule(kPath, Relation::kIsNot, L"C:\\a.txt"));
  ExpectBox(L"path:^C:", Rule(kPath, Relation::kBeginsWith, L"C:"));
  ExpectBox(L"path:$.txt", Rule(kPath, Relation::kEndsWith, L".txt"));
  ExpectBox(L"path:~\\.(txt|log)$", Rule(kPath, Relation::kMatches, L"\\.(txt|log)$"));
  ExpectBox(L"duration:>0.5", Rule(kDuration, Relation::kMoreThan, L"0.5"));
  ExpectBox(L"time:<14:22", Rule(kTime, Relation::kLessThan, L"14:22"));
}

TEST(FilterBoxTest, ANumberWithoutASignIsCompared) {
  ExpectBox(L"pid:42", Rule(kPid, Relation::kIs, L"42"));
  ExpectBox(L"pid:!42", Rule(kPid, Relation::kIsNot, L"42"));
  ExpectBox(L"pid:*42", Rule(kPid, Relation::kContains, L"42"));
}

TEST(FilterBoxTest, AMinusSignExcludes) {
  FilterRule rule = Rule(kPath, Relation::kIs, L"C:\\a.txt");
  rule.action = RuleAction::kExclude;
  ExpectBox(L"-path:=C:\\a.txt", rule);
}

TEST(FilterBoxTest, TheNameHasNoCaseAndSpacesBeforeAnUnsignedValueAreSkipped) {
  ExpectBox(L"PATH:  temp ", Rule(kPath, Relation::kContains, L"temp "));
  ExpectBox(L"path:= temp", Rule(kPath, Relation::kIs, L" temp"));
}

TEST(FilterBoxTest, EverythingElseIsPlainText) {
  for (const wchar_t* const text :
       {L"", L"temp", L"C:\\Temp", L"-c", L":443", L"nam:x", L"path", L"my path:x", L"--path:x"}) {
    ExpectBox(text, std::wstring(text));
  }
  ExpectBox(L" path:x", std::wstring(L"path:x"));
  ExpectBox(L"  -path:x", std::wstring(L" -path:x"));
}

// Only a space before what reads as a rule is dropped.
TEST(FilterBoxTest, PlainTextKeepsItsSpaces) {
  for (const wchar_t* const text : {L" ", L" svc", L"  a", L" C:\\Temp", L" nam:x"}) {
    ExpectBox(text, std::wstring(text));
  }
}

TEST(FilterBoxTest, RefusalsNameTheOffsetInTheText) {
  ExpectRefusedAtMark(L"path:|", {.problem = RuleProblem::kNoValue});
  ExpectRefusedAtMark(L"-path:!*|", {.problem = RuleProblem::kNoValue});
  ExpectRefusedAtMark(L"pid:=|", {.problem = RuleProblem::kNoValue});
  ExpectRefusedAtMark(L"path:|<5", {.problem = RuleProblem::kRelationNotAllowed});
  ExpectRefusedAtMark(L"-exact:|a", {.problem = RuleProblem::kRelationNotAllowed});
  ExpectRefusedAtMark(L"pid:  4|x", {.problem = RuleProblem::kBadNumber});
  ExpectRefusedAtMark(L"time:>|25:00", {.problem = RuleProblem::kBadTime});
  ExpectRefusedAtMark(L"path:~a|[b", {.problem = RuleProblem::kBadPattern,
                                      .pattern = RegexProblem::kUnbalancedBracket});
}

TEST(FilterBoxTest, PlainTextAndAValueHaveOneLengthLimit) {
  const std::wstring longest(kMaxValueLength, L'a');
  ExpectBox(longest, longest);
  std::wstring rule = L"path:";
  rule.resize(kMaxValueLength, L'a');
  ExpectBox(L" " + rule, rule);
  ExpectBox(L"path:=" + longest, Rule(kPath, Relation::kIs, longest));
  ExpectRefused(longest + L"a", {.problem = RuleProblem::kValueTooLong, .offset = kMaxValueLength});
  ExpectRefused(L" " + rule + L"a",
                {.problem = RuleProblem::kValueTooLong, .offset = kMaxValueLength + 1});
  const std::wstring head = L"path:=";
  ExpectRefused(head + longest + L"a",
                {.problem = RuleProblem::kValueTooLong, .offset = head.size() + kMaxValueLength});
}

// Every relation and action over values that start with a sign or a space.
TEST(FilterBoxTest, ABoxWritesTheTextItIsReadFrom) {
  const FilterColumns columns = test::MockColumns();
  std::vector<FilterBox> boxes{std::wstring(),           std::wstring(L"temp"),
                               std::wstring(L" temp"),   std::wstring(L" "),
                               std::wstring(L" path:x"), std::wstring(L"path:x"),
                               std::wstring(L"-path:x"), std::wstring(L"C:\\Temp")};
  for (const std::wstring_view value :
       {L"a", L"=a", L"!a", L"!=a", L"*a", L"!*a", L"^a", L"~a", L"<a", L" a", L"a ", L"-a"}) {
    for (const RuleAction action : {RuleAction::kInclude, RuleAction::kExclude}) {
      for (const Relation relation :
           {Relation::kIs, Relation::kIsNot, Relation::kContains, Relation::kDoesNotContain,
            Relation::kBeginsWith, Relation::kEndsWith}) {
        FilterRule rule = Rule(kPath, relation, value);
        rule.action = action;
        boxes.emplace_back(rule);
      }
      for (const Relation relation : {Relation::kContains, Relation::kBeginsWith}) {
        boxes.emplace_back(Rule(kPid, relation, value));
      }
    }
  }
  for (const Relation relation :
       {Relation::kIs, Relation::kIsNot, Relation::kLessThan, Relation::kMoreThan}) {
    boxes.emplace_back(Rule(kPid, relation, L" 4"));
  }
  for (const FilterBox& box : boxes) {
    ExpectBox(FormatFilterBox(columns, box), box);
  }
}

TEST(FilterBoxTest, ABoxUsesTheShortestForm) {
  const FilterColumns columns = test::MockColumns();
  EXPECT_EQ(FormatFilterBox(columns, Rule(kPath, Relation::kContains, L"a")), L"path:a");
  EXPECT_EQ(FormatFilterBox(columns, Rule(kPath, Relation::kContains, L"=a")), L"path:*=a");
  EXPECT_EQ(FormatFilterBox(columns, Rule(kPath, Relation::kDoesNotContain, L"a")), L"path:!a");
  EXPECT_EQ(FormatFilterBox(columns, Rule(kPath, Relation::kDoesNotContain, L"=a")), L"path:!*=a");
  EXPECT_EQ(FormatFilterBox(columns, Rule(kPid, Relation::kIs, L"4")), L"pid:4");
  EXPECT_EQ(FormatFilterBox(columns, Rule(kPid, Relation::kIsNot, L"4")), L"pid:!4");
  EXPECT_EQ(FormatFilterBox(columns, Rule(kExact, Relation::kIs, L"a")), L"exact:=a");
  EXPECT_THROW(
      [[maybe_unused]] const auto refused = FormatFilterBox(columns, Rule(0, Relation::kIs, L"a")),
      std::invalid_argument);
}

}  // namespace
}  // namespace qi::query
