// Both programs limit where DLLs load from before anything else: the entry point's first statement
// is ApplyLoaderRules, and the linked image limits its static imports to System32.

#include <gtest/gtest.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

#include "qi/native/system_info.h"

namespace qi::startup {
namespace {

namespace fs = std::filesystem;

// Whether the first statement of the program's entry point ends it unless ApplyLoaderRules
// succeeds.
[[nodiscard]] bool AppliesRulesFirst(const std::string& source) {
  static const std::regex kFirst(
      R"(\b(wmain|wWinMain)\([^{;]*\)\s*\{\s*)"
      R"(if \(const qi::Result<void> (\w+) = qi::native::ApplyLoaderRules\(\);\s*!\2\) \{)");
  return std::regex_search(source, kFirst);
}

// Whether the source opens the early symbol session once, after the command line is parsed and
// before Workers, which starts every thread.
[[nodiscard]] bool OpensSessionBeforeThreads(const std::string& source) {
  constexpr std::string_view kOpen = "qi::enrich::OpenEarlySession()";
  const std::size_t parse = source.find("qi::log::ParseCommandLine(");
  const std::size_t open = source.find(kOpen);
  const std::size_t threads = source.find("qi::workers::Workers workers(");
  return parse != std::string::npos && open != std::string::npos && threads != std::string::npos &&
         parse < open && open < threads && source.find(kOpen, open + 1) == std::string::npos;
}

[[nodiscard]] std::string ReadText(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  EXPECT_TRUE(file) << path;
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>{}};
}

template <typename T>
[[nodiscard]] T ReadAt(const std::string& bytes, std::size_t offset) {
  T value{};
  EXPECT_LE(offset + sizeof(T), bytes.size());
  if (offset + sizeof(T) <= bytes.size()) {
    std::memcpy(&value, &bytes.at(offset), sizeof(T));
  }
  return value;
}

// DependentLoadFlags of the image's load configuration (/DEPENDENTLOADFLAG); nullopt without one.
[[nodiscard]] std::optional<std::uint32_t> DependentLoadFlags(const fs::path& image) {
  const std::string bytes = ReadText(image);
  const auto headers = static_cast<std::size_t>(ReadAt<IMAGE_DOS_HEADER>(bytes, 0).e_lfanew);
  const auto nt = ReadAt<IMAGE_NT_HEADERS64>(bytes, headers);
  constexpr std::size_t kEntry =
      offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) +
      (std::size_t{IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG} * sizeof(IMAGE_DATA_DIRECTORY));
  const std::size_t optional_header = headers + offsetof(IMAGE_NT_HEADERS64, OptionalHeader);
  const DWORD rva = ReadAt<IMAGE_DATA_DIRECTORY>(bytes, optional_header + kEntry).VirtualAddress;
  std::size_t section = optional_header + nt.FileHeader.SizeOfOptionalHeader;
  for (WORD i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
    const auto header = ReadAt<IMAGE_SECTION_HEADER>(bytes, section);
    if (rva != 0 && rva >= header.VirtualAddress &&
        rva < header.VirtualAddress + header.SizeOfRawData) {
      return ReadAt<WORD>(bytes, std::size_t{header.PointerToRawData} + rva -
                                     header.VirtualAddress +
                                     offsetof(IMAGE_LOAD_CONFIG_DIRECTORY64, DependentLoadFlags));
    }
    section += sizeof(IMAGE_SECTION_HEADER);
  }
  return std::nullopt;
}

TEST(EntryPointTest, TheLoaderRulesAreTheFirstStatement) {
  for (const std::wstring_view program : {L"qi", L"qinternals"}) {
    const fs::path source = fs::path(QI_SOURCE_DIR) / L"apps" / program / L"main.cpp";
    EXPECT_TRUE(AppliesRulesFirst(ReadText(source))) << source;
  }
}

TEST(EntryPointTest, TheEarlySymbolSessionOpensBeforeAnyThread) {
  const fs::path apps = fs::path(QI_SOURCE_DIR) / L"apps";
  EXPECT_TRUE(OpensSessionBeforeThreads(ReadText(apps / L"qi" / L"main.cpp")));
  EXPECT_TRUE(OpensSessionBeforeThreads(ReadText(apps / L"qinternals" / L"program.cpp")));
  // Planted sources: no call, a call after the threads and one before the command line.
  const std::string parse = "qi::log::ParseCommandLine(arguments);\n";
  const std::string open = "qi::enrich::OpenEarlySession();\n";
  const std::string threads = "qi::workers::Workers workers({}, log);\n";
  EXPECT_TRUE(OpensSessionBeforeThreads(parse + open + threads));
  EXPECT_FALSE(OpensSessionBeforeThreads(parse + threads));
  EXPECT_FALSE(OpensSessionBeforeThreads(parse + threads + open));
  EXPECT_FALSE(OpensSessionBeforeThreads(open + parse + threads));
}

// Planted sources: no call, and a call after another statement.
TEST(EntryPointTest, AMissingOrLaterCallIsFound) {
  const std::string call =
      "  if (const qi::Result<void> rules = qi::native::ApplyLoaderRules(); !rules) {\n";
  EXPECT_TRUE(AppliesRulesFirst("int wmain(int argc, wchar_t** argv) {\n" + call));
  EXPECT_FALSE(AppliesRulesFirst("int wmain(int argc, wchar_t** argv) {\n  return 0;\n"));
  EXPECT_FALSE(
      AppliesRulesFirst("int wmain(int argc, wchar_t** argv) {\n  qi::log::Log log({});\n" + call));
}

TEST(EntryPointTest, StaticImportsLoadFromSystem32) {
  const Result<std::wstring> folder = native::ExecutableFolder();
  ASSERT_TRUE(folder) << folder.error().ToString();
#if defined(__SANITIZE_ADDRESS__)
  constexpr std::uint32_t kExpected = 0;  // The sanitizer's runtime DLL is on PATH.
#else
  constexpr std::uint32_t kExpected = LOAD_LIBRARY_SEARCH_SYSTEM32;
#endif
  for (const std::wstring_view program : {L"qi.exe", L"qinternals.exe"}) {
    EXPECT_EQ(DependentLoadFlags(fs::path(*folder) / program), kExpected) << fs::path(program);
  }
}

// This test executable is linked without /DEPENDENTLOADFLAG: what a program that lost it reads.
TEST(EntryPointTest, AnImageWithoutTheFlagReadsZero) {
  const Result<std::wstring> self = native::ExecutablePath();
  ASSERT_TRUE(self) << self.error().ToString();
  EXPECT_EQ(DependentLoadFlags(*self), 0U);
}

}  // namespace
}  // namespace qi::startup
