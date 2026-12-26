// The shared CSV field: quoting, and the escape of a field a spreadsheet would read as a formula.

#include "qi/common/csv.h"

#include <gtest/gtest.h>

#include <format>
#include <string>
#include <string_view>

namespace qi {
namespace {

TEST(CsvTest, QuotesWhatNeedsIt) {
  EXPECT_EQ(CsvField(L"plain"), L"plain");
  EXPECT_EQ(CsvField(L""), L"");
  EXPECT_EQ(CsvField(L"a,b"), L"\"a,b\"");
  EXPECT_EQ(CsvField(L"say \"hi\""), L"\"say \"\"hi\"\"\"");
  EXPECT_EQ(CsvField(L"line\nbreak"), L"\"line\nbreak\"");
  EXPECT_EQ(CsvField(L"a;b"), L"\"a;b\"");
  EXPECT_EQ(CsvField(L"a\tb"), L"\"a\tb\"");
}

TEST(CsvTest, AFormulaStartGetsAQuoteMark) {
  EXPECT_EQ(CsvField(L"=1+1"), L"'=1+1");
  EXPECT_EQ(CsvField(L"+1"), L"'+1");
  EXPECT_EQ(CsvField(L"-1"), L"'-1");
  EXPECT_EQ(CsvField(L"@SUM(A1)"), L"'@SUM(A1)");
  EXPECT_EQ(CsvField(L" =1+1"), L" '=1+1");
  EXPECT_EQ(CsvField(L"\tmock"), L"\"'\tmock\"");
  EXPECT_EQ(CsvField(L"\rmock"), L"\"'\rmock\"");
  EXPECT_EQ(CsvField(L"=a,b"), L"\"'=a,b\"");
  EXPECT_EQ(CsvField(L"\nmock"), L"\"'\nmock\"");
  EXPECT_EQ(CsvField(L"a=b"), L"a=b");
  EXPECT_EQ(CsvField(L"   "), L"   ");
}

TEST(CsvTest, AFullWidthSignGetsAQuoteMark) {
  EXPECT_EQ(CsvField(L"\xFF1D"
                     L"1"),
            L"'\xFF1D"
            L"1");
  EXPECT_EQ(CsvField(L"\xFF0B"
                     L"1"),
            L"'\xFF0B"
            L"1");
  EXPECT_EQ(CsvField(L"\xFF0D"
                     L"1"),
            L"'\xFF0D"
            L"1");
  EXPECT_EQ(CsvField(L"\xFF20"
                     L"1"),
            L"'\xFF20"
            L"1");
  for (const std::string_view sign :
       {"\xEF\xBC\x9D", "\xEF\xBC\x8B", "\xEF\xBC\x8D", "\xEF\xBC\xA0"}) {
    std::string line;
    AppendCsvField(std::format("{0}1;{0}2", sign), line);
    EXPECT_EQ(line, std::format("\"'{0}1;'{0}2\"", sign));
  }
}

// A spreadsheet that splits at semicolons or tabs starts a cell inside the field, where the quotes
// around the field do not count.
TEST(CsvTest, AFormulaAfterAnotherSeparatorGetsAQuoteMark) {
  EXPECT_EQ(CsvField(L"a;=1+1;b"), L"\"a;'=1+1;b\"");
  EXPECT_EQ(CsvField(L"a\t@b"), L"\"a\t'@b\"");
  EXPECT_EQ(CsvField(L"k\n=2+2;,"), L"\"k\n'=2+2;,\"");
  EXPECT_EQ(CsvField(L"k\r\n-2"), L"\"k\r\n'-2\"");
  EXPECT_EQ(CsvField(L"a; +1"), L"\"a; '+1\"");
  EXPECT_EQ(CsvField(L"a;\"=1"), L"\"a;\"\"'=1\"");
  EXPECT_EQ(CsvField(L"a;b=1"), L"\"a;b=1\"");
}

TEST(CsvTest, Utf8TextBecomesTheSameField) {
  std::string line = "mock,";
  AppendCsvField("plain", line);
  line.push_back(',');
  AppendCsvField("", line);
  line.push_back(',');
  AppendCsvField("=say \"\xC3\xA9\", b", line);
  EXPECT_EQ(line, "mock,plain,,\"'=say \"\"\xC3\xA9\"\", b\"");
}

}  // namespace
}  // namespace qi
