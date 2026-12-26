// The memory limit of a module snapshot's rows.

#include "row_bytes.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <vector>

#include "qi/snapshot/module_snapshot.h"

namespace qi::snapshot::detail {
namespace {

// A process whose rows do not fit is left out; the next smaller one is still taken.
TEST(RowBytesTest, RowsPastTheLimitAreRefusedAndNotCounted) {
  constexpr std::size_t kLength = 32'000;
  constexpr std::size_t kRowBytes = sizeof(ModuleRow) + (kLength * sizeof(wchar_t));
  ModuleRow row;
  row.nt_path = std::wstring(kLength, L'x');
  const std::vector<ModuleRow> three(3, row);
  constexpr std::size_t kFit = 5;
  RowBytes bytes(kFit * kRowBytes);
  EXPECT_TRUE(bytes.Add(three));
  EXPECT_FALSE(bytes.Add(three));
  EXPECT_TRUE(bytes.Add(std::vector<ModuleRow>(2, row)));
  EXPECT_FALSE(bytes.Add(std::vector<ModuleRow>(1)));
}

}  // namespace
}  // namespace qi::snapshot::detail
