// The local time text of the Processes tab's Start Time and the Network tab's Created: the zone's
// offset, blank for 0, and a time before 1970 shown.

#include "qi/services/time_text.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

namespace qi::services {
namespace {

// 2026-12-18T10:20:30Z in FILETIME units.
constexpr std::uint64_t kCreated = 134420628300000000;
// 1601-01-02T00:00:00Z: one day of FILETIME units.
constexpr std::uint64_t kSecondDay = 864000000000;

TEST(TimeTextTest, TheTimeIsInTheZoneAndEmptyForZero) {
  constexpr std::int32_t kUtcPlusOne = -60;
  constexpr std::int32_t kUtcMinusFive = 300;
  EXPECT_EQ(LocalTimeText(kCreated, kUtcPlusOne), L"2026-12-18 11:20:30");
  EXPECT_EQ(LocalTimeText(kCreated, kUtcMinusFive), L"2026-12-18 05:20:30");
  EXPECT_EQ(LocalTimeText(kSecondDay, 0), L"1601-01-02 00:00:00");
  EXPECT_EQ(LocalTimeText(kSecondDay).size(), std::wstring(L"1601-01-02 00:00:00").size());
  EXPECT_EQ(LocalTimeText(0, kUtcPlusOne), L"");
  EXPECT_EQ(LocalTimeText(0), L"");
  EXPECT_EQ(LocalTimeText(kCreated).size(), std::wstring(L"2026-12-18 10:20:30").size());
}

}  // namespace
}  // namespace qi::services
