#include "qi/common/file_extension.h"

#include <gtest/gtest.h>

namespace qi {
namespace {

TEST(FileExtensionTest, AnyCaseMatchesAndANameIsNeeded) {
  EXPECT_TRUE(HasExtension(L"mock.csv", L".csv"));
  EXPECT_TRUE(HasExtension(L"C:\\mock\\a.b.CsV", L".csv"));
  EXPECT_TRUE(HasExtension(L"m.qic", L".qic"));
  EXPECT_FALSE(HasExtension(L".csv", L".csv"));
  EXPECT_FALSE(HasExtension(L"mock.csv.txt", L".csv"));
  EXPECT_FALSE(HasExtension(L"mockcsv", L".csv"));
  EXPECT_FALSE(HasExtension(L"", L".csv"));
}

}  // namespace
}  // namespace qi
