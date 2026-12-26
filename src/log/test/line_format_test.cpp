#include "qi/log/line_format.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

namespace qi::log {
namespace {

constexpr std::int32_t kIndiaOffset = 330;  // +05:30
constexpr native::LocalTime kTime{.year = 2026,
                                  .month = 12,
                                  .day = 7,
                                  .hour = 14,
                                  .minute = 3,
                                  .second = 5,
                                  .millisecond = 23,
                                  .offset_minutes = -300};

TEST(LineFormatTest, FormatsTimeLevelThreadComponentAndMessage) {
  EXPECT_EQ(FormatLine(kTime, LogLevel::kWarn, L"qi-io-1", L"workers", L"message"),
            L"2026-12-07T14:03:05.023-05:00 WARN  [qi-io-1] workers - message");
  native::LocalTime east = kTime;
  east.offset_minutes = kIndiaOffset;
  EXPECT_EQ(FormatLine(east, LogLevel::kError, L"7", L"log", L"x"),
            L"2026-12-07T14:03:05.023+05:30 ERROR [7] log - x");
}

TEST(LineFormatTest, AHiddenCharacterIsAMark) {
  const std::wstring line =
      FormatLine(kTime, LogLevel::kInfo, L"t\n", L"c", L"a\r\nb\x85 c\x2028 d\x9B[8m\x202E");
  EXPECT_TRUE(
      line.ends_with(L"[t\xFFFD] c - a\xFFFD\xFFFD"
                     L"b\xFFFD c\xFFFD d\xFFFD[8m\xFFFD"))
      << line;
}

TEST(LineFormatTest, ParsesLevelNames) {
  EXPECT_EQ(ParseLevel(L"error"), LogLevel::kError);
  EXPECT_EQ(ParseLevel(L"WARN"), LogLevel::kWarn);
  EXPECT_EQ(ParseLevel(L"Info"), LogLevel::kInfo);
  EXPECT_EQ(ParseLevel(L"debug"), LogLevel::kDebug);
  EXPECT_EQ(ParseLevel(L"trace"), LogLevel::kTrace);
  EXPECT_EQ(ParseLevel(L"warning"), std::nullopt);
  EXPECT_EQ(ParseLevel(L""), std::nullopt);
  EXPECT_EQ(ParseLevel(L"1"), std::nullopt);
}

}  // namespace
}  // namespace qi::log
