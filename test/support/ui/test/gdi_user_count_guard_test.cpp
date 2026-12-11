#include "qi/test_support/gdi_user_count_guard.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstdint>
#include <optional>

namespace qi::test_support {
namespace {

constexpr std::optional<std::int64_t> kOneMore = 1;
constexpr std::optional<std::int64_t> kUnchanged = 0;

// A 1x1 monochrome bitmap. A solid brush created after one was deleted is not counted: gdi32
// keeps deleted solid brushes for reuse. Bitmaps are not kept that way (assumed).
[[nodiscard]] wil::unique_hbitmap CreateMockBitmap() {
  return wil::unique_hbitmap(CreateBitmap(1, 1, 1, 1, nullptr));
}

TEST(GdiUserCountGuardTest, CountsAGdiObjectUntilItIsDeleted) {
  // The first GDI call of a process can create objects GDI keeps.
  CreateMockBitmap().reset();
  const GdiUserCountGuard guard;
  wil::unique_hbitmap bitmap = CreateMockBitmap();
  ASSERT_TRUE(bitmap);
  EXPECT_EQ(guard.GdiDelta(), kOneMore);
  bitmap.reset();
  EXPECT_EQ(guard.GdiDelta(), kUnchanged);
  EXPECT_EQ(guard.UserDelta(), kUnchanged);
}

TEST(GdiUserCountGuardTest, CountsAUserObjectUntilItIsDestroyed) {
  wil::unique_hmenu(CreateMenu()).reset();
  const GdiUserCountGuard guard;
  wil::unique_hmenu menu(CreateMenu());
  ASSERT_TRUE(menu);
  EXPECT_EQ(guard.UserDelta(), kOneMore);
  menu.reset();
  EXPECT_EQ(guard.UserDelta(), kUnchanged);
}

}  // namespace
}  // namespace qi::test_support
