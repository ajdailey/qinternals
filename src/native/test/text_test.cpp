#include "qi/native/text.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <compare>
#include <cstdint>
#include <string>
#include <vector>

#include "qi/test_support/result_value.h"

namespace qi::native {
namespace {

TEST(TextTest, RoundTripsUtf8) {
  const std::wstring text = L"a\u00e9\u4e2d\U0001F600";
  const Result<std::string> bytes = Utf16ToUtf8(text);
  ASSERT_TRUE(bytes);
  EXPECT_EQ(*bytes, "a\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80");
  EXPECT_EQ(test_support::ValueOf(Utf8ToUtf16(*bytes)), text);
  EXPECT_EQ(test_support::ValueOf(Utf8ToUtf16("")), L"");
}

TEST(TextTest, RefusesInvalidUtf8) {
  for (const std::string bad : {"\xC0\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xFF", "a\xE4"}) {
    const Result<std::wstring> text = Utf8ToUtf16(bad);
    ASSERT_FALSE(text);
    EXPECT_EQ(text.error().code(), static_cast<std::uint32_t>(ERROR_NO_UNICODE_TRANSLATION));
  }
}

TEST(TextTest, AnUnpairedSurrogateFailsOrIsReplaced) {
  const std::wstring text = {L'a', static_cast<wchar_t>(0xD800), L'b'};
  EXPECT_FALSE(Utf16ToUtf8(text));
  EXPECT_EQ(test_support::ValueOf(Utf16ToUtf8(text, InvalidText::kReplace)),
            "a\xEF\xBF\xBD"
            "b");
}

TEST(TextTest, OrdersAndFindsIgnoringCase) {
  EXPECT_TRUE(CompareIgnoringCase(L"alpha", L"BETA") < 0);
  EXPECT_TRUE(CompareIgnoringCase(L"Beta", L"alpha") > 0);
  EXPECT_TRUE(CompareIgnoringCase(L"MOCK\u00c9", L"mock\u00e9") == 0);
  EXPECT_TRUE(CompareIgnoringCase(L"", L"a") < 0);
  EXPECT_TRUE(ContainsIgnoringCase(L"C:\\Mock\\Caf\u00c9.exe", L"caf\u00e9"));
  EXPECT_TRUE(ContainsIgnoringCase(L"abc", L""));
  EXPECT_TRUE(ContainsIgnoringCase(L"", L""));
  EXPECT_FALSE(ContainsIgnoringCase(L"", L"a"));
  EXPECT_FALSE(ContainsIgnoringCase(L"abc", L"abcd"));
  EXPECT_FALSE(ContainsIgnoringCase(L"abc", L"ac"));
}

TEST(TextTest, TheUpperCaseTableMapsEachCodeUnit) {
  const std::vector<wchar_t> table = UpperCaseTable();
  ASSERT_EQ(table.size(), 0x10000U);
  EXPECT_EQ(table.at(L'a'), L'A');
  EXPECT_EQ(table.at(L'A'), L'A');
  EXPECT_EQ(table.at(L'1'), L'1');
  EXPECT_EQ(table.at(0x00E9), static_cast<wchar_t>(0x00C9));
  EXPECT_EQ(table.at(0x0434), static_cast<wchar_t>(0x0414));
  EXPECT_EQ(table.at(0xD800), static_cast<wchar_t>(0xD800));
  EXPECT_EQ(table.at(0), L'\0');
}

}  // namespace
}  // namespace qi::native
