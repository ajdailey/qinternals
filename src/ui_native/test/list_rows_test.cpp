// The child ids of list rows, decoded. That UI Automation sends these ids is checked on each build
// by the GUI lane's UiaNamesTest.

#include "qi/ui_native/list_rows.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <optional>

namespace qi::ui_native {
namespace {

TEST(ListRowsTest, EachSixteenthIdIsARow) {
  EXPECT_EQ(RowOfAnnotatedChild(16), 0);
  EXPECT_EQ(RowOfAnnotatedChild(32), 1);
  EXPECT_EQ(RowOfAnnotatedChild(272), 16);
  EXPECT_EQ(RowOfAnnotatedChild(32000), 1999);
}

TEST(ListRowsTest, AnyOtherIdIsNoRow) {
  for (const std::uint32_t child :
       {0U, 1U, 2U, 15U, 17U, 31U, 33U, std::numeric_limits<std::uint32_t>::max()}) {
    EXPECT_EQ(RowOfAnnotatedChild(child), std::nullopt) << child;
  }
}

}  // namespace
}  // namespace qi::ui_native
