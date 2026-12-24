#include "qi/common/one_line.h"

#include <gtest/gtest.h>

namespace qi {
namespace {

TEST(OneLineTest, EachControlCharacterIsASpaceAndTheRestStays) {
  EXPECT_EQ(OneLine(L"a\r\n\tb\x1b[2Jc"), L"a   b [2Jc");
  EXPECT_EQ(OneLine(L"\x01\x1f ~\x7f\x80\x9f\x00a0\x4e2d"), L"   ~   \x00a0\x4e2d");
  EXPECT_EQ(OneLine(L""), L"");
}

}  // namespace
}  // namespace qi
