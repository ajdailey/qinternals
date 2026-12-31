// The lines qi writes to its standard streams.

#include "qi/native/console_output.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>

#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

// What `write` puts in a file that stands for stdout.
template <typename Write>
[[nodiscard]] std::string WrittenBy(const Write& write) {
  const test_support::ScopedTempDir dir;
  const std::filesystem::path path = dir.path() / L"out.txt";
  {
    const wil::unique_hfile file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                             FILE_ATTRIBUTE_NORMAL, nullptr));
    EXPECT_TRUE(file);
    const HANDLE before = GetStdHandle(STD_OUTPUT_HANDLE);
    EXPECT_NE(SetStdHandle(STD_OUTPUT_HANDLE, file.get()), FALSE);
    const auto restore =
        wil::scope_exit([before] { static_cast<void>(SetStdHandle(STD_OUTPUT_HANDLE, before)); });
    EXPECT_TRUE(write());
  }
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

TEST(ConsoleOutputTest, AnUnpairedSurrogateIsReplacedAndTheOutputGoesOn) {
  EXPECT_EQ(WrittenBy([] {
              return WriteStandard(StandardStream::kOutput, std::wstring(L"a\xD800") + L"b\r\n") &&
                     WriteStandard(StandardStream::kOutput, L"next");
            }),
            "a\xEF\xBF\xBD"
            "b\r\nnext");
}

TEST(ConsoleOutputTest, AFileGetsTheExactCsvAndCleanText) {
  EXPECT_EQ(WrittenBy([] {
              return WriteStandardLine(StandardStream::kOutput, L"a\x1B[8m", LineKind::kCsv) &&
                     WriteStandardLine(StandardStream::kOutput, L"a\x1B[8m", LineKind::kText);
            }),
            "a\x1B[8m\r\na\xEF\xBF\xBD[8m\r\n");
}

TEST(ConsoleOutputTest, AConsoleGetsNoHiddenCharacter) {
  const std::wstring line =
      L"mock\x202E"
      L"exe\x1B[8m";
  const std::wstring clean =
      L"mock\xFFFD"
      L"exe\xFFFD[8m";
  EXPECT_EQ(StandardLine(line, LineKind::kText, true), clean);
  EXPECT_EQ(StandardLine(line, LineKind::kText, false), clean);
  EXPECT_EQ(StandardLine(line, LineKind::kCsv, true), clean);
  EXPECT_EQ(StandardLine(line, LineKind::kCsv, false), line);
}

}  // namespace
}  // namespace qi::native
