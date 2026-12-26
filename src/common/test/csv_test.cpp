// The shared CSV field: quoting, and the escape of a field a spreadsheet would read as a formula.

#include "qi/common/csv.h"

#include <gtest/gtest.h>

#include <string>

namespace qi {
namespace {

TEST(CsvTest, QuotesWhatNeedsIt) {
  EXPECT_EQ(CsvField(L"plain"), L"plain");
  EXPECT_EQ(CsvField(L""), L"");
  EXPECT_EQ(CsvField(L"a,b"), L"\"a,b\"");
  EXPECT_EQ(CsvField(L"say \"hi\""), L"\"say \"\"hi\"\"\"");
  EXPECT_EQ(CsvField(L"line\nbreak"), L"\"line\nbreak\"");
}

TEST(CsvTest, AFormulaStartGetsAQuoteMark) {
  EXPECT_EQ(CsvField(L"=1+1"), L"'=1+1");
  EXPECT_EQ(CsvField(L"+1"), L"'+1");
  EXPECT_EQ(CsvField(L"-1"), L"'-1");
  EXPECT_EQ(CsvField(L"@SUM(A1)"), L"'@SUM(A1)");
  EXPECT_EQ(CsvField(L"\tmock"), L"'\tmock");
  EXPECT_EQ(CsvField(L"\rmock"), L"\"'\rmock\"");
  EXPECT_EQ(CsvField(L"=a,b"), L"\"'=a,b\"");
  EXPECT_EQ(CsvField(L"a=b"), L"a=b");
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
