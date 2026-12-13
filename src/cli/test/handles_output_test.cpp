#include "qi/cli/handles_output.h"

#include <gtest/gtest.h>

#include <string>

#include "cli_texts.h"
#include "qi/names/handle_name.h"
#include "qi/query/regex_error.h"
#include "qi/services/handle_service.h"

namespace qi::cli {
namespace {

constexpr std::uint32_t kMockPid = 5412;
constexpr std::uint64_t kMockHandle = 0x1C4;
constexpr std::uint32_t kMockAccess = 0x12019F;
constexpr std::uint64_t kMockObject = 0xFFFF0000ABCD;

[[nodiscard]] services::FoundHandle MockRow() {
  services::FoundHandle row;
  row.process = {.pid = kMockPid, .create_time = 1};
  row.process_name = L"explorer.exe";
  row.handle = kMockHandle;
  row.type = L"File";
  row.access = kMockAccess;
  row.object = kMockObject;
  row.name = L"C:\\mock\\a,b.txt";
  row.nt_name = L"\\Device\\HarddiskVolume3\\mock\\a,b.txt";
  return row;
}

TEST(HandlesOutputTest, ARowAsTextAndAsCsv) {
  const HandleTexts texts = test::MockTexts();
  EXPECT_EQ(FormatRow(MockRow(), false, texts),
            L"explorer.exe             pid: 5412   type: File             1C4: C:\\mock\\a,b.txt");
  EXPECT_EQ(CsvRow(MockRow(), false, texts),
            L"explorer.exe,5412,0x1C4,File,0x0012019F,0xFFFF0000ABCD,\"C:\\mock\\a,b.txt\"");
  EXPECT_EQ(NameText(MockRow(), true, texts), L"\\Device\\HarddiskVolume3\\mock\\a,b.txt");
}

TEST(HandlesOutputTest, AReasonTakesTheNameColumn) {
  const HandleTexts texts = test::MockTexts();
  services::FoundHandle row = MockRow();
  row.name.clear();
  row.nt_name.clear();
  row.reason = names::NameReason::kPendingIo;
  EXPECT_EQ(NameText(row, false, texts), L"(name unavailable: pending synchronous I/O)");
  row.reason = names::NameReason::kFailed;
  row.detail = L"mock error";
  EXPECT_EQ(NameText(row, true, texts), L"(name unavailable: mock error)");
  row.reason = names::NameReason::kNone;
  EXPECT_EQ(NameText(row, false, texts), L"");
}

TEST(HandlesOutputTest, CsvFieldsQuoteWhatNeedsIt) {
  EXPECT_EQ(CsvField(L"plain"), L"plain");
  EXPECT_EQ(CsvField(L""), L"");
  EXPECT_EQ(CsvField(L"a,b"), L"\"a,b\"");
  EXPECT_EQ(CsvField(L"say \"hi\""), L"\"say \"\"hi\"\"\"");
  EXPECT_EQ(CsvField(L"line\nbreak"), L"\"line\nbreak\"");
}

TEST(HandlesOutputTest, RefusalsAndFailuresAsLines) {
  const HandleTexts texts = test::MockTexts();
  EXPECT_EQ(PatternRefusal({.problem = query::RegexProblem::kNothingToRepeat, .offset = 0}, texts),
            L"qi: invalid regular expression at character 1: nothing to repeat");
  EXPECT_EQ(SearchFailure(L"mock error", texts), L"qi: handle search failed: mock error");
  HandleTexts broken = texts;
  broken.failed = L"qi: {";
  EXPECT_EQ(SearchFailure(L"mock error", broken), L"qi: {");
}

}  // namespace
}  // namespace qi::cli
