// RowFilter: each relation on text, a number and a missing value; how rules combine; the filter box
// with them; and one read of a column however many rules name it.

#include "qi/query/row_filter.h"

#include <gtest/gtest.h>

#include <array>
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

#include "filter_fixture.h"
#include "qi/query/filter_rule.h"
#include "qi/query/regex.h"

namespace qi::query {
namespace {

using test::kDuration;
using test::kExact;
using test::kName;
using test::kPath;
using test::kPid;
using test::kTime;
using test::MockRow;

constexpr std::uint64_t kMockPid = 42;
constexpr std::array<ColumnId, 3> kShown{kName, kPath, kPid};

[[nodiscard]] std::expected<RowFilter, RuleError> Made(const RuleSet& rules, const FilterBox& box) {
  static const std::shared_ptr<const CaseTable> kUpper = test::AsciiUpper();
  return RowFilter::Make(test::MockColumns(), rules, box, kShown, kUpper);
}

[[nodiscard]] bool Shows(const RuleSet& rules, const MockRow& row, const FilterBox& box = {}) {
  const auto filter = Made(rules, box);
  if (!filter) {
    ADD_FAILURE() << "the rules are refused";
    return false;
  }
  Regex::Workspace workspace;
  return filter->Shows(row, {}, workspace);
}

[[nodiscard]] FilterRule Include(ColumnId column, Relation relation, std::wstring_view value) {
  return {.column = column, .relation = relation, .value = std::wstring(value)};
}

[[nodiscard]] FilterRule Exclude(ColumnId column, Relation relation, std::wstring_view value) {
  FilterRule rule = Include(column, relation, value);
  rule.action = RuleAction::kExclude;
  return rule;
}

[[nodiscard]] FilterRule Off(FilterRule rule) {
  rule.enabled = false;
  return rule;
}

TEST(RowFilterTest, RelationsOnTextIgnoreCase) {
  MockRow row;
  row.With(kPath, L"C:\\Temp\\Mock.txt");
  const auto shows = [&row](Relation relation, std::wstring_view value) {
    return Shows({Include(kPath, relation, value)}, row);
  };
  EXPECT_TRUE(shows(Relation::kIs, L"c:\\temp\\mock.TXT"));
  EXPECT_FALSE(shows(Relation::kIs, L"c:\\temp\\mock.TX"));
  EXPECT_FALSE(shows(Relation::kIs, L"c:\\temp\\mock.TXTa"));
  EXPECT_FALSE(shows(Relation::kIsNot, L"c:\\temp\\mock.TXT"));
  EXPECT_TRUE(shows(Relation::kIsNot, L"c:\\temp"));
  EXPECT_TRUE(shows(Relation::kContains, L"\\TEMP\\"));
  EXPECT_FALSE(shows(Relation::kContains, L"temq"));
  EXPECT_FALSE(shows(Relation::kDoesNotContain, L"\\TEMP\\"));
  EXPECT_TRUE(shows(Relation::kDoesNotContain, L"temq"));
  EXPECT_TRUE(shows(Relation::kBeginsWith, L"c:\\t"));
  EXPECT_FALSE(shows(Relation::kBeginsWith, L"temp"));
  EXPECT_TRUE(shows(Relation::kEndsWith, L".TXT"));
  EXPECT_FALSE(shows(Relation::kEndsWith, L"mock"));
  EXPECT_FALSE(shows(Relation::kEndsWith, L"xC:\\Temp\\Mock.txt"));
  EXPECT_TRUE(shows(Relation::kMatches, L"^c:.*\\.(txt|log)$"));
  EXPECT_FALSE(shows(Relation::kMatches, L"^temp"));
}

// Values whose start repeats inside them, where a search has to go back to a shorter match.
TEST(RowFilterTest, ContainsFindsAValueThatRepeatsItsStart) {
  const auto contains = [](std::wstring_view text, std::wstring_view value) {
    MockRow row;
    row.With(kPath, std::wstring(text));
    return Shows({Include(kPath, Relation::kContains, value)}, row);
  };
  EXPECT_TRUE(contains(L"aaab", L"aab"));
  EXPECT_TRUE(contains(L"abababac", L"ababac"));
  EXPECT_TRUE(contains(L"aabaaabaaac", L"aabaaac"));
  EXPECT_FALSE(contains(L"abababab", L"ababac"));
  EXPECT_FALSE(contains(L"aacab", L"aab"));
  EXPECT_FALSE(contains(L"", L"a"));
}

TEST(RowFilterTest, RelationsOnNumbers) {
  constexpr std::uint64_t kHalfSecond = 5'000'000;
  constexpr std::uint64_t kNoon = 432'000'000'000;
  MockRow row;
  row.With(kPid, kMockPid).With(kDuration, kHalfSecond).With(kTime, kNoon);
  const auto shows = [&row](ColumnId column, Relation relation, std::wstring_view value) {
    return Shows({Include(column, relation, value)}, row);
  };
  EXPECT_TRUE(shows(kPid, Relation::kIs, L"0x2A"));
  EXPECT_FALSE(shows(kPid, Relation::kIs, L"4"));
  EXPECT_FALSE(shows(kPid, Relation::kIsNot, L"42"));
  EXPECT_TRUE(shows(kPid, Relation::kIsNot, L"4"));
  EXPECT_TRUE(shows(kPid, Relation::kLessThan, L"43"));
  EXPECT_FALSE(shows(kPid, Relation::kLessThan, L"42"));
  EXPECT_TRUE(shows(kPid, Relation::kMoreThan, L"41"));
  EXPECT_FALSE(shows(kPid, Relation::kMoreThan, L"42"));
  // The other relations read the text of the number.
  EXPECT_TRUE(shows(kPid, Relation::kContains, L"2"));
  EXPECT_FALSE(shows(kPid, Relation::kBeginsWith, L"2"));
  EXPECT_TRUE(shows(kDuration, Relation::kIs, L"0.5"));
  EXPECT_TRUE(shows(kDuration, Relation::kMoreThan, L"0.4999999"));
  EXPECT_TRUE(shows(kTime, Relation::kIs, L"12:00"));
  EXPECT_TRUE(shows(kTime, Relation::kLessThan, L"12:00:00.0000001"));
  EXPECT_FALSE(shows(kTime, Relation::kMoreThan, L"12:00:00"));
}

TEST(RowFilterTest, OnlyTheNegativeRelationsMatchAMissingValue) {
  const MockRow row;
  for (const auto& [relation, matches] : {std::pair(Relation::kIs, false),
                                          {Relation::kIsNot, true},
                                          {Relation::kContains, false},
                                          {Relation::kDoesNotContain, true},
                                          {Relation::kBeginsWith, false},
                                          {Relation::kEndsWith, false},
                                          {Relation::kMatches, false}}) {
    EXPECT_EQ(Shows({Include(kPath, relation, L"a")}, row), matches);
    EXPECT_EQ(Shows({Exclude(kPath, relation, L"a")}, row), !matches);
  }
  for (const auto& [relation, matches] : {std::pair(Relation::kIs, false),
                                          {Relation::kIsNot, true},
                                          {Relation::kLessThan, false},
                                          {Relation::kMoreThan, false}}) {
    EXPECT_EQ(Shows({Include(kPid, relation, L"4")}, row), matches);
  }
}

TEST(RowFilterTest, AnEmptyTextIsNotAMissingValue) {
  MockRow empty;
  empty.With(kPath, L"");
  const RuleSet is_empty{Include(kPath, Relation::kIs, L"")};
  EXPECT_TRUE(Shows(is_empty, empty));
  EXPECT_FALSE(Shows(is_empty, MockRow()));
  EXPECT_FALSE(Shows({Include(kPath, Relation::kIsNot, L"")}, empty));
  EXPECT_TRUE(Shows({Include(kPath, Relation::kMatches, L"^$")}, empty));
}

// The row mock.exe, C:\Temp, 42 under `rules` and `box`, and rules that match it or miss it.
[[nodiscard]] bool ShowsWith(const RuleSet& rules, const FilterBox& box = {}) {
  MockRow row;
  row.With(kName, L"mock.exe").With(kPath, L"C:\\Temp").With(kPid, kMockPid);
  return Shows(rules, row, box);
}
[[nodiscard]] FilterRule NameHit() { return Include(kName, Relation::kIs, L"mock.exe"); }
[[nodiscard]] FilterRule NameMiss() { return Include(kName, Relation::kIs, L"other.exe"); }
[[nodiscard]] FilterRule PathHit() { return Include(kPath, Relation::kContains, L"temp"); }
[[nodiscard]] FilterRule PathMiss() { return Include(kPath, Relation::kContains, L"windows"); }
[[nodiscard]] FilterRule Hides() { return Exclude(kPid, Relation::kIs, L"42"); }
[[nodiscard]] FilterRule HidesNot() { return Exclude(kPid, Relation::kIs, L"4"); }

TEST(RowFilterLogicTest, IncludeRulesOnOneColumnAreAlternatives) {
  EXPECT_TRUE(ShowsWith({NameMiss(), NameHit()}));
  EXPECT_TRUE(ShowsWith({NameHit(), NameMiss()}));
  EXPECT_FALSE(ShowsWith({NameMiss(), NameMiss()}));
}

TEST(RowFilterLogicTest, EachColumnWithIncludeRulesMustMatch) {
  EXPECT_TRUE(ShowsWith({NameHit(), PathHit()}));
  EXPECT_FALSE(ShowsWith({NameHit(), PathMiss()}));
  EXPECT_FALSE(ShowsWith({NameMiss(), PathHit()}));
  EXPECT_TRUE(ShowsWith({NameMiss(), PathHit(), NameHit(), PathMiss()}));
}

TEST(RowFilterLogicTest, AMatchingExcludeRuleHidesWhateverElseMatches) {
  EXPECT_FALSE(ShowsWith({NameHit(), PathHit(), Hides()}));
  EXPECT_FALSE(ShowsWith({Hides(), NameHit()}));
  EXPECT_FALSE(ShowsWith({HidesNot(), Hides()}));
  EXPECT_FALSE(ShowsWith({NameHit(), Exclude(kName, Relation::kContains, L"mock")}));
  EXPECT_TRUE(ShowsWith({NameHit(), HidesNot()}));
}

TEST(RowFilterLogicTest, WithoutAnIncludeRuleEveryRowShowsThatNoneExcludes) {
  EXPECT_TRUE(ShowsWith({}));
  EXPECT_TRUE(ShowsWith({HidesNot()}));
  EXPECT_FALSE(ShowsWith({Hides()}));
}

TEST(RowFilterLogicTest, RulesThatAreOffDoNotCount) {
  EXPECT_TRUE(ShowsWith({Off(NameMiss())}));
  EXPECT_TRUE(ShowsWith({Off(Hides()), PathHit()}));
  EXPECT_FALSE(ShowsWith({Off(NameHit()), NameMiss()}));
}

TEST(RowFilterLogicTest, PlainTextInTheBoxIsSearchedInTheShownColumns) {
  EXPECT_TRUE(ShowsWith({}, std::wstring(L"MOCK")));
  EXPECT_TRUE(ShowsWith({}, std::wstring(L"temp")));
  EXPECT_TRUE(ShowsWith({}, std::wstring(L"42")));
  EXPECT_FALSE(ShowsWith({}, std::wstring(L"windows")));
  MockRow hidden;
  hidden.With(kExact, L"mock");
  EXPECT_FALSE(Shows({}, hidden, std::wstring(L"mock")));
}

TEST(RowFilterLogicTest, TheBoxNarrowsWhatTheRulesShow) {
  EXPECT_TRUE(ShowsWith({NameHit()}, std::wstring(L"temp")));
  EXPECT_FALSE(ShowsWith({NameHit()}, std::wstring(L"windows")));
  EXPECT_FALSE(ShowsWith({NameMiss()}, std::wstring(L"temp")));
  EXPECT_FALSE(ShowsWith({Hides()}, std::wstring(L"temp")));
  // A rule in the box is no alternative to the rules on its column.
  EXPECT_TRUE(ShowsWith({NameHit()}, Include(kName, Relation::kContains, L"mock")));
  EXPECT_FALSE(ShowsWith({NameHit()}, NameMiss()));
  EXPECT_FALSE(ShowsWith({NameMiss()}, NameHit()));
  EXPECT_FALSE(ShowsWith({NameHit()}, Hides()));
  EXPECT_TRUE(ShowsWith({NameHit()}, HidesNot()));
}

TEST(RowFilterTest, AColumnIsReadOnceForAllItsRules) {
  MockRow row;
  row.With(kPath, L"C:\\Temp").With(kPid, kMockPid);
  const RuleSet rules{
      Exclude(kPath, Relation::kIs, L"a"),     Exclude(kPath, Relation::kMatches, L"^b"),
      Include(kPath, Relation::kIs, L"c"),     Include(kPath, Relation::kContains, L"temp"),
      Exclude(kPid, Relation::kIs, L"4"),      Include(kPid, Relation::kMoreThan, L"4"),
      Include(kPid, Relation::kContains, L"9")};
  EXPECT_TRUE(Shows(rules, row, std::wstring(L"42")));
  EXPECT_EQ(row.TextReads(kPath), 1);
  EXPECT_EQ(row.NumberReads(kPath), 0);
  EXPECT_EQ(row.TextReads(kPid), 1);
  EXPECT_EQ(row.NumberReads(kPid), 1);
  EXPECT_EQ(row.TextReads(kTime) + row.NumberReads(kTime), 0);
}

TEST(RowFilterTest, ABoxRuleThatIsOffDoesNotCount) {
  MockRow row;
  row.With(kName, L"mock");
  EXPECT_TRUE(Shows({}, row, Off(Include(kName, Relation::kIs, L"zz"))));
  EXPECT_TRUE(Shows({}, row, Off(Exclude(kName, Relation::kIs, L"mock"))));
}

TEST(RowFilterTest, ASetTooLongToStoreIsRefused) {
  constexpr std::size_t kLongRules = 20;
  constexpr std::size_t kFirstPast = 15;
  const RuleSet rules(kLongRules,
                      Include(kPath, Relation::kContains, std::wstring(kMaxValueLength, L'a')));
  const auto filter = Made(rules, {});
  ASSERT_FALSE(filter);
  EXPECT_EQ(filter.error(), (RuleError{.problem = RuleProblem::kSetTooLarge, .rule = kFirstPast}));
}

TEST(RowFilterTest, RefusalsSeparateTheRulesFromTheBox) {
  const FilterRule bad = Include(kPid, Relation::kIs, L"4x");
  const auto rules = Made({Off(bad)}, {});
  ASSERT_FALSE(rules);
  EXPECT_EQ(rules.error(), (RuleError{.problem = RuleProblem::kBadNumber, .offset = 1, .rule = 0}));
  const auto box = Made({}, bad);
  ASSERT_FALSE(box);
  EXPECT_EQ(box.error(), (RuleError{.problem = RuleProblem::kBadNumber, .offset = 1}));
  const auto text = Made({}, std::wstring(kMaxValueLength + 1, L'a'));
  ASSERT_FALSE(text);
  EXPECT_EQ(text.error(),
            (RuleError{.problem = RuleProblem::kValueTooLong, .offset = kMaxValueLength}));
}

TEST(RowFilterTest, AMissingTableOrAnUnknownShownColumnThrows) {
  const FilterColumns columns = test::MockColumns();
  constexpr std::array<ColumnId, 1> kUnknown{0};
  EXPECT_THROW([[maybe_unused]] const auto refused = RowFilter::Make(columns, {}, {}, {}, nullptr),
               std::invalid_argument);
  EXPECT_THROW([[maybe_unused]] const auto refused =
                   RowFilter::Make(columns, {}, {}, {}, std::make_shared<const CaseTable>(1)),
               std::invalid_argument);
  EXPECT_THROW([[maybe_unused]] const auto refused =
                   RowFilter::Make(columns, {}, {}, kUnknown, test::AsciiUpper()),
               std::invalid_argument);
}

TEST(RowFilterTest, AStopRequestEndsAPatternsSearch) {
  constexpr std::size_t kUnits = 4096;
  MockRow row;
  row.With(kPath, std::wstring(kUnits, L'a') + L"b");
  const auto filter = Made({Include(kPath, Relation::kMatches, L"b")}, {});
  ASSERT_TRUE(filter);
  Regex::Workspace workspace;
  std::stop_source stop;
  EXPECT_TRUE(filter->Shows(row, stop.get_token(), workspace));
  stop.request_stop();
  EXPECT_FALSE(filter->Shows(row, stop.get_token(), workspace));
}

}  // namespace
}  // namespace qi::query
