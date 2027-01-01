// FoldedText::IsIn compares each code unit of a text at most twice, whatever the two texts are.

#include "folded_text.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>

#include "filter_fixture.h"

namespace qi::query::detail {
namespace {

// The longest path Windows allows, of one letter, and a value that repeats the letter: starting
// again at each code unit would take 100 comparisons for each.
TEST(FoldedTextTest, ASearchComparesEachCodeUnitAtMostTwice) {
  constexpr std::size_t kLongestPath = 32'767;
  constexpr std::size_t kRepeats = 100;
  const std::wstring text(kLongestPath, L'a');
  const FoldedText value(std::wstring(kRepeats, L'a') + L"b", test::AsciiUpper());
  std::size_t compared = 0;
  EXPECT_FALSE(value.IsIn(text, compared));
  EXPECT_GE(compared, text.size());
  EXPECT_LE(compared, 2 * text.size());
}

}  // namespace
}  // namespace qi::query::detail
