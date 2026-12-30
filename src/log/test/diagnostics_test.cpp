// The stored zip writer and the diagnostics bundle, read back by a reader written here with a
// bitwise CRC-32.

#include "qi/log/diagnostics.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "qi/log/zip.h"
#include "qi/native/folders.h"
#include "qi/native/system_info.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::log {
namespace {

namespace fs = std::filesystem;
using test_support::ScopedTempDir;

constexpr std::uint32_t kLocalHeader = 0x04034B50U;
constexpr std::uint32_t kCentralHeader = 0x02014B50U;
constexpr std::uint32_t kEndOfCentral = 0x06054B50U;
constexpr std::size_t kEndSize = 22;
constexpr std::size_t kLocalSize = 30;
constexpr std::size_t kCentralSize = 46;
constexpr std::uint32_t kCrcInitial = 0xFFFFFFFFU;
constexpr std::uint32_t kPolynomial = 0xEDB88320U;
constexpr unsigned kBitsPerByte = 8;
constexpr std::size_t kEntrySize = 70000;
constexpr std::size_t kByteStep = 7;

[[nodiscard]] std::uint32_t BitwiseCrc32(std::span<const unsigned char> bytes) {
  std::uint32_t crc = kCrcInitial;
  for (const unsigned char byte : bytes) {
    crc ^= byte;
    for (unsigned bit = 0; bit < kBitsPerByte; ++bit) {
      crc = (crc >> 1U) ^ (kPolynomial & (0U - (crc & 1U)));
    }
  }
  return ~crc;
}

class Reader {
 public:
  explicit Reader(std::vector<unsigned char> bytes) : bytes_(std::move(bytes)) {}
  [[nodiscard]] std::uint32_t U16(std::size_t at) const {
    return bytes_.at(at) | (static_cast<std::uint32_t>(bytes_.at(at + 1)) << kBitsPerByte);
  }
  [[nodiscard]] std::uint32_t U32(std::size_t at) const {
    return U16(at) | (U16(at + 2) << (2 * kBitsPerByte));
  }
  [[nodiscard]] std::span<const unsigned char> Span(std::size_t at, std::size_t size) const {
    EXPECT_LE(at + size, bytes_.size());
    return std::span(bytes_).subspan(at, size);
  }
  [[nodiscard]] std::size_t size() const { return bytes_.size(); }

 private:
  std::vector<unsigned char> bytes_;
};

// Field offsets in the end record, a central header and a local header (APPNOTE 4.3).
struct Offsets {
  static constexpr std::size_t kEndCount = 10;
  static constexpr std::size_t kEndCentral = 16;
  static constexpr std::size_t kCentralMethod = 10;
  static constexpr std::size_t kCentralCrc = 16;
  static constexpr std::size_t kCentralCompressed = 20;
  static constexpr std::size_t kCentralSize = 24;
  static constexpr std::size_t kCentralName = 28;
  static constexpr std::size_t kCentralLocal = 42;
  static constexpr std::size_t kLocalCrc = 14;
  static constexpr std::size_t kLocalSize = 22;
  static constexpr std::size_t kLocalName = 26;
  static constexpr std::size_t kLocalExtra = 28;
};

// Entry name to data, each entry's stored CRC, sizes and method checked against its bytes and
// its central directory record.
[[nodiscard]] std::map<std::string, std::string> ReadZip(const Reader& zip) {
  std::map<std::string, std::string> entries;
  const std::size_t end = zip.size() - kEndSize;
  EXPECT_EQ(zip.U32(end), kEndOfCentral);
  const std::uint32_t count = zip.U16(end + Offsets::kEndCount);
  std::size_t central = zip.U32(end + Offsets::kEndCentral);
  for (std::uint32_t i = 0; i < count; ++i) {
    EXPECT_EQ(zip.U32(central), kCentralHeader);
    EXPECT_EQ(zip.U16(central + Offsets::kCentralMethod), 0U);  // Stored.
    const std::uint32_t crc = zip.U32(central + Offsets::kCentralCrc);
    const std::uint32_t size = zip.U32(central + Offsets::kCentralSize);
    EXPECT_EQ(zip.U32(central + Offsets::kCentralCompressed), size);
    const std::uint32_t name_size = zip.U16(central + Offsets::kCentralName);
    const std::size_t local = zip.U32(central + Offsets::kCentralLocal);
    const auto name_bytes = zip.Span(central + kCentralSize, name_size);
    const std::string name(name_bytes.begin(), name_bytes.end());

    EXPECT_EQ(zip.U32(local), kLocalHeader) << name;
    EXPECT_EQ(zip.U32(local + Offsets::kLocalCrc), crc) << name;
    EXPECT_EQ(zip.U32(local + Offsets::kLocalSize), size) << name;
    EXPECT_EQ(zip.U16(local + Offsets::kLocalName), name_size) << name;
    const auto data =
        zip.Span(local + kLocalSize + name_size + zip.U16(local + Offsets::kLocalExtra), size);
    EXPECT_EQ(BitwiseCrc32(data), crc) << name;
    entries.emplace(name, std::string(data.begin(), data.end()));
    central += kCentralSize + name_size;
  }
  return entries;
}

[[nodiscard]] std::vector<unsigned char> ReadFile(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

TEST(DiagnosticsTest, Crc32MatchesTheCheckValue) {
  const std::string check = "123456789";
  EXPECT_EQ(Crc32(std::as_bytes(std::span(check))), 0xCBF43926U);
  EXPECT_EQ(Crc32({}), 0U);
}

TEST(DiagnosticsTest, AStoredZipReadsBackWithEachCrc) {
  std::vector<ZipEntry> entries(2);
  entries.at(0).name = "a.txt";
  for (std::size_t i = 0; i < kEntrySize; ++i) {
    entries.at(0).data.push_back(static_cast<std::byte>(i * kByteStep));
  }
  entries.at(1).name = "\xC3\xA9.txt";
  const Result<std::vector<std::byte>> zip = BuildStoredZip(entries, native::LocalTimeNow());
  ASSERT_TRUE(zip);
  std::vector<unsigned char> bytes;
  for (const std::byte b : *zip) {
    bytes.push_back(static_cast<unsigned char>(b));
  }
  const std::map<std::string, std::string> read = ReadZip(Reader(std::move(bytes)));
  ASSERT_EQ(read.size(), 2U);
  EXPECT_EQ(read.at("a.txt").size(), kEntrySize);
  EXPECT_TRUE(read.at("\xC3\xA9.txt").empty());
}

TEST(DiagnosticsTest, TheBundleHoldsTheRecentLinesSettingsAndFacts) {
  const ScopedTempDir dir;
  const fs::path settings = dir.path() / L"qinternals.conf";
  std::ofstream(settings, std::ios::binary) << "version=1\nlog.file=true\n";
  const DiagnosticsInput input{.recent_lines = {L"line one", L"line two"},
                               .settings_file_name = L"qinternals.conf",
                               .windows = L"Windows: test",
                               .probe_report = L"probes: test"};
  const Result<native::HeldDirectory> folder = native::HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(folder);
  const Result<std::wstring> path = WriteDiagnostics(*folder, input, NoCaptureStatistics());
  ASSERT_TRUE(path) << path.error().ToString();
  const std::wstring name = fs::path(*path).filename().wstring();
  EXPECT_TRUE(name.starts_with(L"qinternals-diagnostics-"));
  EXPECT_TRUE(name.ends_with(std::format(L"-{}.zip", native::CurrentProcessId())))
      << "a program that saves in the same second writes another file";
  const std::map<std::string, std::string> read = ReadZip(Reader(ReadFile(*path)));
  ASSERT_EQ(read.size(), 5U);
  EXPECT_EQ(read.at("log.txt"), "line one\r\nline two\r\n");
  EXPECT_EQ(read.at("qinternals.conf"), "version=1\nlog.file=true\n");
  EXPECT_EQ(read.at("windows.txt"), "Windows: test");
  EXPECT_EQ(read.at("probes.txt"), "probes: test");
  EXPECT_EQ(read.at("capture-statistics.txt"), "no capture\r\n");
}

// The settings file `text`, as the bundle holds it.
[[nodiscard]] std::string SettingsInBundle(const std::string& text) {
  const ScopedTempDir dir;
  std::ofstream(dir.path() / L"qinternals.conf", std::ios::binary) << text;
  const DiagnosticsInput input{.settings_file_name = L"qinternals.conf",
                               .withheld_keys = {L"mock.server"}};
  const Result<native::HeldDirectory> folder = native::HeldDirectory::Open(dir.path().wstring());
  if (!folder) {
    return "no folder";
  }
  const Result<std::wstring> path = WriteDiagnostics(*folder, input, NoCaptureStatistics());
  return path ? ReadZip(Reader(ReadFile(*path))).at("qinternals.conf") : "no bundle";
}

TEST(DiagnosticsTest, TheBundleHasNoWithheldValueHoweverTheLineIsWritten) {
  for (const std::string line :
       {"mock.server=https://mock-host/x", "mock.server =https://mock-host/x",
        "Mock.Server=https://mock-host/x", "#mock.server=https://mock-host/x",
        "  mock.server\t= mock-host"}) {
    EXPECT_EQ(SettingsInBundle("version=1\r\n" + line + "\r\nlog.file=true"),
              "version=1\r\nmock.server=<set>\r\nlog.file=true")
        << line;
  }
  EXPECT_EQ(SettingsInBundle("version=1\nMock.Server = \nlog.file=true\n"),
            "version=1\nlog.file=true\n");
  EXPECT_EQ(SettingsInBundle("version=1\nmock.sever=https://mock-host/x\n"),
            "version=1\n<withheld>\n");
  EXPECT_EQ(SettingsInBundle(std::string("m\0o\0c\0k\0", 8)), "<withheld>");
}

TEST(DiagnosticsTest, TheBundleTakesTheLogFileAndLeavesOutAMissingSettingsFile) {
  const ScopedTempDir dir;
  fs::create_directory(dir.path() / L"logs");
  std::ofstream(dir.path() / L"logs" / L"qi.log", std::ios::binary) << "file line\r\n";
  const DiagnosticsInput input{.log_file_name = L"qi.log",
                               .settings_file_name = L"qinternals.conf"};
  const Result<native::HeldDirectory> folder = native::HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(folder);
  const Result<std::wstring> path = WriteDiagnostics(*folder, input, NoCaptureStatistics());
  ASSERT_TRUE(path);
  const std::map<std::string, std::string> read = ReadZip(Reader(ReadFile(*path)));
  EXPECT_EQ(read.size(), 4U);
  EXPECT_EQ(read.at("log.txt"), "file line\r\n");
  EXPECT_FALSE(read.contains("qinternals.conf"));
}

TEST(DiagnosticsTest, TheBundleRefusesALinkedSettingsFile) {
  const ScopedTempDir dir;
  const fs::path elsewhere = dir.path() / L"elsewhere.txt";
  std::ofstream(elsewhere, std::ios::binary) << "secret";
  ASSERT_NE(CreateHardLinkW((dir.path() / L"qinternals.conf").c_str(), elsewhere.c_str(), nullptr),
            0);
  const DiagnosticsInput input{.settings_file_name = L"qinternals.conf"};
  const Result<native::HeldDirectory> folder = native::HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(folder);
  const Result<std::wstring> path = WriteDiagnostics(*folder, input, NoCaptureStatistics());
  ASSERT_TRUE(path);
  const std::map<std::string, std::string> read = ReadZip(Reader(ReadFile(*path)));
  EXPECT_EQ(read.at("qinternals.conf").find("secret"), std::string::npos);
  EXPECT_NE(read.at("qinternals.conf").find("not read"), std::string::npos);
}

TEST(DiagnosticsTest, TheBundleRefusesAJunctionAsTheLogsFolder) {
  const ScopedTempDir dir;
  const ScopedTempDir target;
  std::ofstream(target.path() / L"qi.log", std::ios::binary) << "secret";
  // mklink /J needs no elevation.
  const std::wstring command =
      std::format(L"cmd.exe /d /c mklink /J \"{}\" \"{}\" >nul", (dir.path() / L"logs").wstring(),
                  target.path().wstring());
  ASSERT_EQ(_wsystem(command.c_str()), 0);
  const DiagnosticsInput input{.log_file_name = L"qi.log"};
  const Result<native::HeldDirectory> folder = native::HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(folder);
  const Result<std::wstring> path = WriteDiagnostics(*folder, input, NoCaptureStatistics());
  ASSERT_TRUE(path);
  const std::map<std::string, std::string> read = ReadZip(Reader(ReadFile(*path)));
  EXPECT_EQ(read.at("log.txt").find("secret"), std::string::npos);
  EXPECT_NE(read.at("log.txt").find("not read"), std::string::npos);
  fs::remove(dir.path() / L"logs");  // The junction, not its target.
}

}  // namespace
}  // namespace qi::log
