// Admin lane: what a helper may do to an elevated process that shielded itself.

#include <gtest/gtest.h>
#include <windows.h>

#include <set>
#include <string>

#include "low_rights.h"
#include "process_shield.h"
#include "qi/native/elevation.h"
#include "qi/test_support/result_value.h"

namespace qi::native {
namespace {

TEST(ShieldAdminTest, AHelperMayOnlyReadTheBasicsOfAnElevatedProcess) {
  const auto elevation = test_support::ValueOf(QueryElevation());
  ASSERT_TRUE(elevation && elevation->elevated);
  const Result<void> shielded = ShieldThisProcess();
  ASSERT_TRUE(shielded) << shielded.error().ToString();
  EXPECT_EQ(RightsOfAHelperBeyond(ElevatedBasics()), std::set<std::wstring>{});
  EXPECT_EQ(RightsOfThisThread().size(), AllRights()) << "this process keeps its own";
}

}  // namespace
}  // namespace qi::native
