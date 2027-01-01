// The stored form of a rule set: round trip, each refusal at its offset, and no cut text that reads
// as fewer or shorter rules.

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "filter_fixture.h"
#include "qi/query/filter_rule.h"
#include "qi/query/filter_text.h"
#include "qi/query/regex_error.h"

namespace qi::query {
namespace {

using test::kDuration;
using test::kName;
using test::kPath;
using test::kPid;
using test::kTime;

[[nodiscard]] RuleSet EachRelation() {
  return {
      {.column = kName, .relation = Relation::kIs, .value = L"mock.exe"},
      {.column = kName, .relation = Relation::kIsNot, .value = L"", .enabled = false},
      {.column = kPath, .relation = Relation::kContains, .value = L"\\Temp\\"},
      {.column = kPath,
       .relation = Relation::kDoesNotContain,
       .value = L" a b ",
       .action = RuleAction::kExclude},
      {.column = kPath, .relation = Relation::kBeginsWith, .value = L"C:"},
      {.column = kPath, .relation = Relation::kEndsWith, .value = L".txt"},
      {.column = kPath, .relation = Relation::kMatches, .value = L"^[a-z];$"},
      {.column = kDuration, .relation = Relation::kLessThan, .value = L"0.5"},
      {.column = kTime,
       .relation = Relation::kMoreThan,
       .value = L"14:22",
       .action = RuleAction::kExclude,
       .enabled = false},
  };
}

void ExpectRefused(std::wstring_view text, const RuleError& error) {
  const auto parsed = ParseStoredRules(test::MockColumns(), text);
  ASSERT_FALSE(parsed) << std::wstring(text);
  EXPECT_EQ(parsed.error(), error) << std::wstring(text);
}

// `marked` has a bar at the offset of its refusal, which `error` leaves out.
void ExpectRefusedAtMark(std::wstring_view marked, RuleError error) {
  const auto [text, offset] = test::TakeMark(marked);
  error.offset = offset;
  ExpectRefused(text, error);
}

TEST(StoredRulesTest, TheFormIsStable) {
  const FilterColumns columns = test::MockColumns();
  EXPECT_EQ(FormatStoredRules(columns, {}), L"0;");
  EXPECT_EQ(FormatStoredRules(columns, EachRelation()),
            L"9;on include name is mock.exe;off include name is_not ;"
            L"on include path contains \\Temp\\;on exclude path not_contains  a b ;"
            L"on include path begins C:;on include path ends .txt;"
            L"on include path matches ^[a-z]%003B$;on include duration less 0.5;"
            L"off exclude time more 14:22;");
}

TEST(StoredRulesTest, RulesReadBack) {
  const FilterColumns columns = test::MockColumns();
  // The last value: escapes, a line break, both halves of a surrogate pair alone, then a pair.
  RuleSet escaped = EachRelation();
  std::wstring value = L"%;%003B\r\n\t\x7F ";
  constexpr wchar_t kHigh = 0xD83D;
  constexpr wchar_t kLow = 0xDE00;
  value += {kLow, kHigh, L'a', kHigh, kLow, L'\0'};
  escaped.push_back({.column = kPath, .value = value});
  for (const RuleSet& rules : {RuleSet(), EachRelation(), escaped}) {
    const auto stored = FormatStoredRules(columns, rules);
    ASSERT_TRUE(stored);
    EXPECT_EQ(stored->find_first_of(L"\r\n\t"), std::wstring::npos);
    EXPECT_EQ(ParseStoredRules(columns, *stored), rules);
  }
  const auto stored = FormatStoredRules(columns, {escaped.back()});
  ASSERT_TRUE(stored);
  EXPECT_TRUE(stored->starts_with(
      L"1;on include path contains %0025%003B%0025003B%000D%000A%0009%007F %DE00%D83Da"));
}

// Each cut of the text is refused, at a rule's end and inside the last value too.
TEST(StoredRulesTest, NoCutTextReads) {
  const FilterColumns columns = test::MockColumns();
  const std::wstring stored = FormatStoredRules(columns, EachRelation()).value_or(L"");
  ASSERT_FALSE(stored.empty());
  for (std::size_t size = 0; size < stored.size(); ++size) {
    EXPECT_FALSE(ParseStoredRules(columns, std::wstring_view(stored).substr(0, size))) << size;
  }
}

TEST(StoredRulesTest, RefusalsNameTheOffsetInTheText) {
  const auto in_rule = [](RuleProblem problem) { return RuleError{.problem = problem, .rule = 0}; };
  ExpectRefusedAtMark(L"|", {.problem = RuleProblem::kBadForm});
  ExpectRefusedAtMark(L"|;", {.problem = RuleProblem::kBadForm});
  ExpectRefusedAtMark(L"|version2;", {.problem = RuleProblem::kBadForm});
  ExpectRefusedAtMark(L"1|", {.problem = RuleProblem::kCutShort});
  ExpectRefusedAtMark(L"1;|", {.problem = RuleProblem::kCutShort});
  ExpectRefusedAtMark(L"1;on include path is a|", {.problem = RuleProblem::kCutShort});
  ExpectRefusedAtMark(L"0;|on include path is a;", {.problem = RuleProblem::kBadForm});
  ExpectRefusedAtMark(L"1;|;", in_rule(RuleProblem::kBadForm));
  ExpectRefusedAtMark(L"1;|yes include path is a;", in_rule(RuleProblem::kBadForm));
  ExpectRefusedAtMark(L"1;on |hide path is a;", in_rule(RuleProblem::kBadForm));
  ExpectRefusedAtMark(L"1;on include |path;", in_rule(RuleProblem::kBadForm));
  ExpectRefusedAtMark(L"1;on include |nope is a;", in_rule(RuleProblem::kUnknownColumn));
  ExpectRefusedAtMark(L"1;on include path |like a;", in_rule(RuleProblem::kBadForm));
  ExpectRefusedAtMark(L"1;on include path |is;", in_rule(RuleProblem::kBadForm));
  ExpectRefusedAtMark(L"1;on include path is a|%00;", in_rule(RuleProblem::kBadEscape));
  ExpectRefusedAtMark(L"1;on include path is a|%00g0;", in_rule(RuleProblem::kBadEscape));
  ExpectRefusedAtMark(L"1;on include path |less 4;", in_rule(RuleProblem::kRelationNotAllowed));
  ExpectRefusedAtMark(L"1;on include path contains |;", in_rule(RuleProblem::kNoValue));
}

// A line break, a tab or half a surrogate pair is written as an escape only.
TEST(StoredRulesTest, UnitsThatNeedAnEscapeAreRefusedWithoutOne) {
  const std::wstring head = L"1;on include path is a";
  constexpr wchar_t kHigh = 0xD83D;
  for (const wchar_t unit : {L'\r', L'\t', L'\0', L'\x7F', kHigh}) {
    ExpectRefused(head + unit + L"b;",
                  {.problem = RuleProblem::kBadForm, .offset = head.size(), .rule = 0});
  }
}

// The offset of a refused value counts the escapes before it.
TEST(StoredRulesTest, AValuesRefusalIsPlacedPastItsEscapes) {
  ExpectRefusedAtMark(L"2;off include pid is 4;on include path matches %003Ba|);",
                      {.problem = RuleProblem::kBadPattern,
                       .rule = 1,
                       .pattern = RegexProblem::kUnbalancedParenthesis});
}

TEST(StoredRulesTest, TheCountAndTheLengthHaveLimits) {
  const FilterColumns columns = test::MockColumns();
  const auto rules = [](std::size_t count) {
    std::wstring text = std::to_wstring(count) + L";";
    for (std::size_t rule = 0; rule < count; ++rule) {
      text += L"on include pid is 4;";
    }
    return text;
  };
  const auto most = ParseStoredRules(columns, rules(kMaxRules));
  ASSERT_TRUE(most);
  EXPECT_EQ(most->size(), kMaxRules);
  ExpectRefused(rules(kMaxRules + 1), {.problem = RuleProblem::kTooManyRules, .offset = 0});
  ExpectRefused(std::wstring(kMaxStoredLength + 1, L'9'),
                {.problem = RuleProblem::kSetTooLarge, .offset = kMaxStoredLength});
  ExpectRefused(std::wstring(kMaxStoredLength, L'9'),
                {.problem = RuleProblem::kTooManyRules, .offset = 0});
  const std::wstring head = L"1;on include path is ";
  EXPECT_TRUE(ParseStoredRules(columns, head + std::wstring(kMaxValueLength, L'a') + L";"));
  ExpectRefused(
      head + std::wstring(kMaxValueLength + 1, L'a') + L";",
      {.problem = RuleProblem::kValueTooLong, .offset = head.size() + kMaxValueLength, .rule = 0});
}

TEST(StoredRulesTest, AnInvalidSetIsNotWritten) {
  const auto stored = FormatStoredRules(
      test::MockColumns(), {{.column = kPid, .relation = Relation::kIs, .value = L"x"}});
  ASSERT_FALSE(stored);
  EXPECT_EQ(stored.error(), (RuleError{.problem = RuleProblem::kBadNumber, .rule = 0}));
}

}  // namespace
}  // namespace qi::query
