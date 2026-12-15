// Regex: the syntax it accepts and refuses, matches with and without a case table, and time
// linear in the subject on patterns that make a backtracking engine exponential.

#include "qi/query/regex.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The regex fuzz target's harness, compiled into this test.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace qi::query {
namespace {

// ASCII letters folded to upper case; every other code unit to itself.
[[nodiscard]] std::shared_ptr<const CaseTable> AsciiUpper() {
  auto table = std::make_shared<CaseTable>(kCaseTableSize);
  for (std::size_t unit = 0; unit < kCaseTableSize; ++unit) {
    table->at(unit) =
        static_cast<wchar_t>(unit >= L'a' && unit <= L'z' ? unit - (L'a' - L'A') : unit);
  }
  return table;
}

// A pattern compiled for a test; a refused pattern is a test failure and finds nothing.
class Compiled {
 public:
  explicit Compiled(std::wstring_view pattern, std::shared_ptr<const CaseTable> fold = nullptr)
      : regex_(Regex::Compile(pattern, std::move(fold))) {
    if (!regex_) {
      ADD_FAILURE() << "pattern refused at " << regex_.error().offset;
    }
  }

  [[nodiscard]] bool Finds(std::wstring_view text) const { return regex_ && regex_->Search(text); }

 private:
  std::expected<Regex, RegexError> regex_;
};

[[nodiscard]] std::expected<Regex, RegexError> Refused(std::wstring_view pattern) {
  return Regex::Compile(pattern);
}

TEST(RegexTest, MatchesLiteralsAnywhere) {
  EXPECT_TRUE(Compiled(L"System32").Finds(L"C:\\Windows\\System32\\mock.dll"));
  EXPECT_FALSE(Compiled(L"System64").Finds(L"C:\\Windows\\System32\\mock.dll"));
  EXPECT_TRUE(Compiled(L"").Finds(L"anything"));
  EXPECT_TRUE(Compiled(L"").Finds(L""));
  EXPECT_FALSE(Compiled(L"a").Finds(L""));
}

TEST(RegexTest, AnchorsDotAndEscapes) {
  EXPECT_TRUE(Compiled(L"^C:").Finds(L"C:\\mock"));
  EXPECT_FALSE(Compiled(L"^mock").Finds(L"C:\\mock"));
  EXPECT_TRUE(Compiled(L"\\.dll$").Finds(L"mock.dll"));
  EXPECT_FALSE(Compiled(L"\\.dll$").Finds(L"mock.dll.mui"));
  EXPECT_TRUE(Compiled(L"m.ck").Finds(L"mock"));
  EXPECT_FALSE(Compiled(L"m\\.ck").Finds(L"mock"));
  EXPECT_TRUE(Compiled(L"\\\\Device\\\\").Finds(L"\\Device\\HarddiskVolume3"));
  EXPECT_TRUE(Compiled(L"a\\tb").Finds(L"a\tb"));
  EXPECT_TRUE(Compiled(L"^$").Finds(L""));
}

TEST(RegexTest, ClassesAndRanges) {
  EXPECT_TRUE(Compiled(L"Volume[0-9]+\\\\").Finds(L"\\Device\\HarddiskVolume12\\"));
  EXPECT_FALSE(Compiled(L"Volume[0-9]+\\\\").Finds(L"\\Device\\HarddiskVolumeX\\"));
  EXPECT_TRUE(Compiled(L"[^a-z]").Finds(L"abc1"));
  EXPECT_FALSE(Compiled(L"[^a-z]").Finds(L"abc"));
  EXPECT_TRUE(Compiled(L"[]x]").Finds(L"]"));
  EXPECT_TRUE(Compiled(L"[a-]").Finds(L"-"));
  EXPECT_TRUE(Compiled(L"\\d\\d\\d").Finds(L"ID-123"));
  EXPECT_FALSE(Compiled(L"\\d\\d\\d").Finds(L"ID-12"));
  EXPECT_TRUE(Compiled(L"^\\w+$").Finds(L"mock_1"));
  EXPECT_FALSE(Compiled(L"^\\w+$").Finds(L"mock 1"));
  EXPECT_TRUE(Compiled(L"\\s").Finds(L"a b"));
  EXPECT_TRUE(Compiled(L"^\\S+$").Finds(L"ab"));
  EXPECT_TRUE(Compiled(L"^[\\D]+$").Finds(L"abc"));
  EXPECT_FALSE(Compiled(L"^[\\D]+$").Finds(L"ab1"));
  EXPECT_TRUE(Compiled(L"[\\]]").Finds(L"]"));
}

TEST(RegexTest, GroupsAlternationAndQuantifiers) {
  EXPECT_TRUE(Compiled(L"\\.(dll|exe)$").Finds(L"mock.exe"));
  EXPECT_TRUE(Compiled(L"\\.(dll|exe)$").Finds(L"mock.dll"));
  EXPECT_FALSE(Compiled(L"\\.(dll|exe)$").Finds(L"mock.sys"));
  EXPECT_TRUE(Compiled(L"^(?:ab)+$").Finds(L"ababab"));
  EXPECT_FALSE(Compiled(L"^(?:ab)+$").Finds(L"ababa"));
  EXPECT_TRUE(Compiled(L"^a|b|c$").Finds(L"c"));
  EXPECT_TRUE(Compiled(L"^colou?r$").Finds(L"color"));
  EXPECT_TRUE(Compiled(L"^colou?r$").Finds(L"colour"));
  EXPECT_TRUE(Compiled(L"^a{3}$").Finds(L"aaa"));
  EXPECT_FALSE(Compiled(L"^a{3}$").Finds(L"aaaa"));
  EXPECT_TRUE(Compiled(L"^a{2,}$").Finds(L"aaaaa"));
  EXPECT_FALSE(Compiled(L"^a{2,}$").Finds(L"a"));
  EXPECT_TRUE(Compiled(L"^a{1,3}b$").Finds(L"aaab"));
  EXPECT_FALSE(Compiled(L"^a{1,3}b$").Finds(L"aaaab"));
  EXPECT_TRUE(Compiled(L"^x{0}y$").Finds(L"y"));
  EXPECT_TRUE(Compiled(L"^a*?b+?$").Finds(L"aab"));
  EXPECT_TRUE(Compiled(L"^()*$").Finds(L""));
  EXPECT_TRUE(Compiled(L"^(a|)+$").Finds(L"aa"));
  EXPECT_TRUE(Compiled(L"^((a|b)c)*$").Finds(L"acbc"));
  EXPECT_FALSE(Compiled(L"^((a|b)c)*$").Finds(L"acb"));
}

TEST(RegexTest, TheCaseTableFoldsLiteralsAndClasses) {
  const std::shared_ptr<const CaseTable> upper = AsciiUpper();
  EXPECT_TRUE(Compiled(L"system32", upper).Finds(L"C:\\Windows\\SYSTEM32"));
  EXPECT_TRUE(Compiled(L"^[a-c]+$", upper).Finds(L"AbC"));
  EXPECT_FALSE(Compiled(L"[^a]", upper).Finds(L"A"));
  EXPECT_FALSE(Compiled(L"system32").Finds(L"C:\\Windows\\SYSTEM32"));
  EXPECT_THROW([[maybe_unused]] const auto refused =
                   Regex::Compile(L"a", std::make_shared<const CaseTable>(1)),
               std::invalid_argument);
}

TEST(RegexTest, RefusesWhatItDoesNotSupport) {
  const auto expect = [](std::wstring_view pattern, RegexProblem problem, std::size_t offset) {
    const std::expected<Regex, RegexError> regex = Refused(pattern);
    ASSERT_FALSE(regex) << std::wstring(pattern);
    EXPECT_EQ(regex.error(), (RegexError{.problem = problem, .offset = offset}))
        << std::wstring(pattern);
  };
  expect(L"(ab", RegexProblem::kUnbalancedParenthesis, 0);
  expect(L"ab)", RegexProblem::kUnbalancedParenthesis, 2);
  expect(L"a[bc", RegexProblem::kUnbalancedBracket, 1);
  expect(L"*a", RegexProblem::kNothingToRepeat, 0);
  expect(L"a**", RegexProblem::kNothingToRepeat, 2);
  expect(L"^*", RegexProblem::kNothingToRepeat, 1);
  expect(L"(|*)", RegexProblem::kNothingToRepeat, 2);
  expect(L"a{2,1}", RegexProblem::kBadRepeat, 1);
  expect(L"a{101}", RegexProblem::kBadRepeat, 1);
  expect(L"a{x}", RegexProblem::kBadRepeat, 1);
  expect(L"a{2", RegexProblem::kBadRepeat, 1);
  expect(L"a\\", RegexProblem::kBadEscape, 1);
  expect(L"\\1", RegexProblem::kBadEscape, 0);
  expect(L"\\b", RegexProblem::kBadEscape, 0);
  expect(L"[z-a]", RegexProblem::kBadRange, 1);
  expect(L"[a-\\d]", RegexProblem::kBadRange, 1);
  expect(L"(?=a)", RegexProblem::kUnsupportedGroup, 0);
  expect(std::wstring(kMaxGroupDepth + 1, L'(') + std::wstring(kMaxGroupDepth + 1, L')'),
         RegexProblem::kTooDeep, kMaxGroupDepth);
  // The quantifier whose copies pass the limit: the second "{100}".
  constexpr std::size_t kSecondRepeat = 10;
  expect(L"(((a{100}){100}){100})", RegexProblem::kTooLarge, kSecondRepeat);
}

// A pattern past the length limit is refused; one at it, of the widest class items, compiles fast.
TEST(RegexTest, CompileTimeIsBoundedByThePatternLength) {
  const std::expected<Regex, RegexError> long_pattern =
      Regex::Compile(std::wstring(kMaxPatternLength + 1, L'a'));
  ASSERT_FALSE(long_pattern);
  EXPECT_EQ(long_pattern.error(),
            (RegexError{.problem = RegexProblem::kTooLarge, .offset = kMaxPatternLength}));
  std::wstring wide = L"[";
  while (wide.size() + 3 < kMaxPatternLength) {
    wide += L"\\W";
  }
  wide += L"]";
  const auto started = std::chrono::steady_clock::now();
  EXPECT_TRUE(Compiled(wide, AsciiUpper()).Finds(L"-"));
  EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(1));
}

TEST(RegexTest, NestingUpToTheLimitCompiles) {
  const std::wstring pattern =
      std::wstring(kMaxGroupDepth, L'(') + L"a" + std::wstring(kMaxGroupDepth, L')');
  EXPECT_TRUE(Compiled(pattern).Finds(L"a"));
}

// (a|aa)*b over a long run of a's with no b, and (a?){30}a{30}: exponential for a backtracking
// engine, a step per instruction and code unit here.
TEST(RegexTest, MatchingIsLinearInTheSubject) {
  const std::wstring subject(100000, L'a');
  const auto started = std::chrono::steady_clock::now();
  EXPECT_FALSE(Compiled(L"(a|aa)*b").Finds(subject));
  EXPECT_TRUE(Compiled(L"^(a?){30}a{30}$").Finds(std::wstring(30, L'a')));
  EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(10));
}

TEST(RegexTest, AStopRequestEndsTheSearch) {
  const std::expected<Regex, RegexError> regex = Regex::Compile(L"b");
  ASSERT_TRUE(regex);
  std::stop_source stop;
  stop.request_stop();
  EXPECT_FALSE(regex->Search(std::wstring(4096, L'a') + L"b", stop.get_token()));
  EXPECT_TRUE(regex->Search(std::wstring(4096, L'a') + L"b"));
}

// One workspace across searches and patterns gives the answers a fresh search gives.
TEST(RegexTest, AWorkspaceServesManySearches) {
  const std::expected<Regex, RegexError> long_pattern = Regex::Compile(L"(a|b)*c{2,5}d$");
  const std::expected<Regex, RegexError> short_pattern = Regex::Compile(L"x");
  ASSERT_TRUE(long_pattern.has_value());
  ASSERT_TRUE(short_pattern.has_value());
  Regex::Workspace workspace;
  for (const std::wstring_view text : {L"ababccd", L"abd", L"", L"xccccd", L"ccx"}) {
    EXPECT_EQ(long_pattern->Search(text, {}, workspace), long_pattern->Search(text))
        << std::wstring(text);
    EXPECT_EQ(short_pattern->Search(text, {}, workspace), short_pattern->Search(text))
        << std::wstring(text);
  }
  Regex::Workspace moved = std::move(workspace);
  EXPECT_TRUE(long_pattern->Search(L"cccd", {}, moved));
}

// Each seed of the regex fuzz target through the harness, and whether its pattern compiles.
TEST(RegexTest, ReplaysTheFuzzCorpus) {
  const std::map<std::wstring, bool> compiles = {
      {L"alternation.bin", true}, {L"bad_escape.bin", false}, {L"class.bin", true},
      {L"literal.bin", true},     {L"nested_star.bin", true}, {L"repeat.bin", true},
      {L"too_large.bin", false},  {L"unbalanced.bin", false},
  };
  std::size_t seeds = 0;
  for (const auto& entry : std::filesystem::directory_iterator(QI_REGEX_CORPUS)) {
    std::ifstream file(entry.path(), std::ios::binary);
    const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                  std::istreambuf_iterator<char>());
    std::vector<std::uint8_t> bytes(chars.size());
    std::ranges::transform(chars, bytes.begin(),
                           [](char c) { return static_cast<std::uint8_t>(c); });
    EXPECT_EQ(LLVMFuzzerTestOneInput(bytes.data(), bytes.size()), 0) << entry.path();
    const auto found = compiles.find(entry.path().filename().wstring());
    ASSERT_NE(found, compiles.end()) << "a seed without an expected outcome: " << entry.path();
    // UTF-16LE, as the harness reads it; wchar_t is UTF-16LE on Windows.
    std::wstring text(bytes.size() / sizeof(wchar_t), L'\0');
    std::memcpy(text.data(), bytes.data(), text.size() * sizeof(wchar_t));
    EXPECT_EQ(Regex::Compile(text.substr(0, text.find(L'\0'))).has_value(), found->second)
        << entry.path();
    ++seeds;
  }
  EXPECT_EQ(seeds, compiles.size());
}

}  // namespace
}  // namespace qi::query
