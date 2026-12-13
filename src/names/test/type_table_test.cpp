#include "qi/names/type_table.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

namespace qi::names {
namespace {

TEST(TypeTableTest, NamesByIndexAndListsSorted) {
  constexpr std::uint16_t kFileIndex = 40;
  const TypeTable table(
      {{.index = kFileIndex, .name = L"File"}, {.index = 3, .name = L"Directory"}});
  EXPECT_EQ(table.Name(kFileIndex), kFileType);
  EXPECT_EQ(table.Name(3), std::wstring_view(L"Directory"));
  EXPECT_EQ(table.Name(4), std::wstring_view());
  EXPECT_EQ(table.Name(kFileIndex + 1), std::wstring_view());
  EXPECT_EQ(table.Names(), (std::vector<std::wstring>{L"Directory", L"File"}));
  EXPECT_EQ(TypeTable().Name(0), std::wstring_view());
}

}  // namespace
}  // namespace qi::names
