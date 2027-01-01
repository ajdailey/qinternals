// Each seed of the filter_expr fuzz target through its harness.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace qi::query::fuzz {
int FilterExprOneInput(const std::uint8_t* data, std::size_t size);
}  // namespace qi::query::fuzz

namespace qi::query {
namespace {

TEST(FilterCorpusTest, ReplaysTheFuzzCorpus) {
  const std::set<std::wstring> expected{
      L"bad_escape.bin",    L"bad_number.bin",    L"bad_pattern.bin", L"contains.bin",
      L"cut_short.bin",     L"escaped_plain.bin", L"escapes.bin",     L"is_not.bin",
      L"logic.bin",         L"missing_cells.bin", L"number.bin",      L"pattern.bin",
      L"plain.bin",         L"raw_control.bin",   L"signs.bin",       L"time.bin",
      L"unknown_column.bin"};
  std::set<std::wstring> replayed;
  for (const auto& entry : std::filesystem::directory_iterator(QI_FILTER_EXPR_CORPUS)) {
    std::ifstream file(entry.path(), std::ios::binary);
    const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                  std::istreambuf_iterator<char>());
    std::vector<std::uint8_t> bytes(chars.size());
    std::ranges::transform(chars, bytes.begin(),
                           [](char c) { return static_cast<std::uint8_t>(c); });
    EXPECT_EQ(fuzz::FilterExprOneInput(bytes.data(), bytes.size()), 0) << entry.path();
    replayed.insert(entry.path().filename().wstring());
  }
  EXPECT_EQ(replayed, expected);
}

}  // namespace
}  // namespace qi::query
