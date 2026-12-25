// Names matched to objects through this process's own handles.

#include "own_handles.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "qi/capture/open_objects.h"
#include "qi/native/handles.h"

namespace qi::capture {
namespace {

using native::SystemHandle;

constexpr std::uint32_t kOwnPid = 100;
constexpr std::uint32_t kOtherPid = 200;
constexpr std::uint64_t kLow = 0xFFFF'B000'0000'1000;
constexpr std::uint64_t kHigh = 0xFFFF'B000'0000'2000;

// The listed handle was closed and its value used again before it was duplicated: the name goes to
// the address of the key that was duplicated.
TEST(OwnHandlesTest, ANameGoesToTheObjectOfItsOwnHandle) {
  const std::vector<SystemHandle> table{{.pid = kOtherPid, .value = 8, .object = kLow},
                                        {.pid = kOwnPid, .value = 8, .object = kHigh},
                                        {.pid = kOwnPid, .value = 12, .object = kLow}};
  const std::vector<OpenObject> objects = detail::ObjectsOf(
      {{.value = 12, .name = L"low"}, {.value = 8, .name = L"high"}}, table, kOwnPid);
  ASSERT_EQ(objects.size(), 2U);
  EXPECT_EQ(objects.at(0).object, kLow);
  EXPECT_EQ(objects.at(0).name, L"low");
  EXPECT_EQ(objects.at(1).object, kHigh);
  EXPECT_EQ(objects.at(1).name, L"high");
}

TEST(OwnHandlesTest, AHandleWithoutARowOrAnAddressIsLeftOutAndAnObjectIsListedOnce) {
  const std::vector<SystemHandle> table{{.pid = kOwnPid, .value = 4, .object = 0},
                                        {.pid = kOwnPid, .value = 8, .object = kLow},
                                        {.pid = kOwnPid, .value = 12, .object = kLow}};
  const std::vector<OpenObject> objects = detail::ObjectsOf({{.value = 4, .name = L"withheld"},
                                                             {.value = 8, .name = L"low"},
                                                             {.value = 12, .name = L"low"},
                                                             {.value = 16, .name = L"missing"}},
                                                            table, kOwnPid);
  ASSERT_EQ(objects.size(), 1U);
  EXPECT_EQ(objects.at(0).name, L"low");
}

// A key named by a later handle is not asked for; one whose handles closed meanwhile is not open.
TEST(OwnHandlesTest, AKeyWithoutANameCountsOnceAndOnlyWhileItIsOpen) {
  constexpr std::uint64_t kClosed = 0xFFFF'B000'0000'3000;
  const std::vector<SystemHandle> table{{.pid = kOtherPid, .value = 4, .object = kLow},
                                        {.pid = kOwnPid, .value = 8, .object = kLow},
                                        {.pid = kOwnPid, .value = 12, .object = kHigh}};
  EXPECT_EQ(detail::StillOpen({kLow, kClosed}, table), 1U);
}

}  // namespace
}  // namespace qi::capture
