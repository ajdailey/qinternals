#include <gtest/gtest.h>

namespace qi::planted {

int Clean();

namespace {

TEST(PlantedCleanTest, Returns0) { EXPECT_EQ(Clean(), 0); }

}  // namespace
}  // namespace qi::planted
