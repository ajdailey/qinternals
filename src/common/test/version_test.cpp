#include "qi/common/version.h"

#include <gtest/gtest.h>

#include <format>
#include <regex>
#include <string>

namespace qi {
namespace {

TEST(VersionTest, VersionIsMajorMinorPatch) {
  EXPECT_TRUE(std::regex_match(std::wstring(kVersion), std::wregex(L"[0-9]+\\.[0-9]+\\.[0-9]+")));
  EXPECT_EQ(std::format(L"{}.{}.{}", kVersionParts.at(0), kVersionParts.at(1), kVersionParts.at(2)),
            kVersion);
}

// QI_TEST_ARCHITECTURE is the architecture CMake detected for the compiler; held in a
// std::wstring so the assertion compares a value built at run time.
TEST(VersionTest, ArchitectureMatchesTheBuild) {
  const std::wstring expected = L"" QI_TEST_ARCHITECTURE;
  EXPECT_EQ(kArchitecture, expected);
}

}  // namespace
}  // namespace qi
