#include "qi/test_support/handle_count_guard.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstdint>
#include <optional>

namespace qi::test_support {
namespace {

TEST(HandleCountGuardTest, CountsAnOpenHandleUntilItCloses) {
  const HandleCountGuard guard;
  wil::unique_handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  ASSERT_TRUE(event);
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(1));
  event.reset();
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
}

}  // namespace
}  // namespace qi::test_support
