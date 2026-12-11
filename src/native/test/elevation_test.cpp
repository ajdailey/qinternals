#include "qi/native/elevation.h"

#include <gtest/gtest.h>

#include <cstdint>

#include "qi/native/windows_build.h"

namespace qi::native {
namespace {

// The first build of the Windows 10 releases QInternals supports (19044 and 19045 share it).
constexpr std::uint32_t kOldestBuild = 19041;
constexpr std::uint32_t kWindowsMajor = 10;

TEST(ElevationTest, TypeAgreesWithElevated) {
  const Result<Elevation> elevation = QueryElevation();
  ASSERT_TRUE(elevation.has_value()) << elevation.error().ToString();
  if (elevation->type == ElevationType::kFull) {
    EXPECT_TRUE(elevation->elevated);
  }
  if (elevation->type == ElevationType::kLimited) {
    EXPECT_FALSE(elevation->elevated);
  }
}

TEST(WindowsBuildTest, ReportsASupportedBuild) {
  const Result<WindowsBuild> build = QueryWindowsBuild();
  ASSERT_TRUE(build.has_value()) << build.error().ToString();
  EXPECT_EQ(build->major, kWindowsMajor);
  EXPECT_EQ(build->minor, 0U);
  EXPECT_GE(build->build, kOldestBuild);
}

}  // namespace
}  // namespace qi::native
