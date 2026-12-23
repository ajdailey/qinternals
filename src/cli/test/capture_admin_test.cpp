// Admin lane: needs an elevated token. qi capture as a process on this system: --seconds writes
// this process's file, registry and UDP actions; the first Ctrl+C writes the file, a second one and
// a closed console leave none; a killed one's sessions are stopped by the next. No capture session
// of a qi.exe that ended by itself is left.

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi_process.h"
#include "scoped_test_key.h"

namespace qi::cli {
namespace {

using native::testing::LoopbackSocket;
using test::QiProcess;
using test::ScopedConsole;
using test_support::ScopedTempDir;

constexpr std::chrono::milliseconds kBound{30000};
constexpr std::chrono::milliseconds kChildBound{60000};
constexpr std::string_view kRecording = "Recording";

[[nodiscard]] std::string TextOf(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>{}};
}

[[nodiscard]] std::vector<std::wstring> FilesIn(const ScopedTempDir& folder) {
  std::vector<std::wstring> names;
  for (const auto& entry : std::filesystem::directory_iterator(folder.path())) {
    names.push_back(entry.path().filename().wstring());
  }
  return names;
}

// A header row and a last row that ends.
[[nodiscard]] bool Whole(std::string_view csv) {
  return csv.starts_with("Time (UTC") && csv.ends_with("\r\n");
}

// Whether a line of `csv` has every text of `parts`.
[[nodiscard]] bool HasRow(std::string_view csv, const std::vector<std::string>& parts) {
  while (!csv.empty()) {
    const std::size_t end = csv.find('\n');
    const std::string_view line = csv.substr(0, end);
    if (std::ranges::all_of(parts,
                            [line](const std::string& part) { return line.contains(part); })) {
      return true;
    }
    csv.remove_prefix(end == std::string_view::npos ? csv.size() : end + 1);
  }
  return false;
}

[[nodiscard]] std::wstring CaptureTo(const std::filesystem::path& csv,
                                     std::wstring_view options = {}) {
  return std::format(L"capture -o \"{}\" {}", csv.wstring(), options);
}

TEST(CaptureProcessTest, SecondsWriteThisProcessesActions) {
  const ScopedTempDir folder;
  const std::filesystem::path csv = folder.path() / L"mock.csv";
  const std::filesystem::path written = folder.path() / L"mock-action.txt";
  const capture::test::ScopedTestKey key;
  Result<LoopbackSocket> sender = LoopbackSocket::BindUdp(false);
  Result<LoopbackSocket> receiver = LoopbackSocket::BindUdp(false);
  ASSERT_TRUE(sender && receiver);
  QiProcess qi(CaptureTo(csv, L"--seconds 3"));
  ASSERT_TRUE(qi.Prints(kRecording, kBound)) << qi.output();
  EXPECT_EQ(qi.Sessions(), 2U);
  std::ofstream(written) << "mock";
  key.SetValue(1);
  constexpr std::array<std::byte, 4> kDatagram{};
  EXPECT_TRUE(sender->SendTo(*receiver, kDatagram).has_value());

  EXPECT_EQ(qi.Ends(kBound), std::optional<DWORD>(0)) << qi.output();
  EXPECT_EQ(qi.Sessions(), 0U);
  const std::string text = TextOf(csv);
  EXPECT_TRUE(Whole(text));
  const std::string pid = std::format(",{},", GetCurrentProcessId());
  EXPECT_TRUE(HasRow(text, {pid, ",WriteFile,", ":\\", "mock-action.txt", ",SUCCESS,"}));
  EXPECT_TRUE(HasRow(text, {pid, ",RegSetValue,", "\\QInternalsTest\\capture-", ",SUCCESS,"}));
  EXPECT_TRUE(HasRow(text, {pid, ",UDP Send,", std::format("127.0.0.1:{}", receiver->port())}));
}

// Child, which has a console of its own: qi.exe in it, and one Ctrl+C.
TEST(CaptureCtrlCChild, DISABLED_TheFirstWritesTheFile) {
  const ScopedTempDir folder;
  const std::filesystem::path csv = folder.path() / L"mock.csv";
  ASSERT_NE(SetConsoleCtrlHandler(nullptr, FALSE), 0);  // qi.exe inherits whether it is ignored.
  QiProcess qi(CaptureTo(csv, L"--no-stacks"));
  ASSERT_TRUE(qi.Prints(kRecording, kBound)) << qi.output();
  ASSERT_NE(SetConsoleCtrlHandler(nullptr, TRUE), 0);  // This process ignores its own Ctrl+C.
  ASSERT_NE(GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0), 0);
  EXPECT_EQ(qi.Ends(kBound), std::optional<DWORD>(0)) << qi.output();
  EXPECT_EQ(qi.Sessions(), 0U);
  EXPECT_TRUE(Whole(TextOf(csv)));
  EXPECT_EQ(FilesIn(folder), std::vector<std::wstring>{L"mock.csv"});
}

// Child: the second Ctrl+C comes while the recording stops or the file is written.
TEST(CaptureCtrlCChild, DISABLED_TheSecondLeavesNoFile) {
  const ScopedTempDir folder;
  ASSERT_NE(SetConsoleCtrlHandler(nullptr, FALSE), 0);
  QiProcess qi(CaptureTo(folder.path() / L"mock.csv"));
  ASSERT_TRUE(qi.Prints(kRecording, kBound)) << qi.output();
  ASSERT_NE(SetConsoleCtrlHandler(nullptr, TRUE), 0);
  ASSERT_NE(GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0), 0);
  ASSERT_NE(GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0), 0);
  EXPECT_EQ(qi.Ends(kBound), std::optional<DWORD>(1)) << qi.output();
  EXPECT_TRUE(qi.output().contains("was not written")) << qi.output();
  EXPECT_EQ(qi.Sessions(), 0U);
  EXPECT_TRUE(FilesIn(folder).empty());
}

void RunChild(std::wstring_view name) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"CaptureCtrlCChild", name), kChildBound);
  ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
  EXPECT_EQ(child->exit_code, 0U) << child->output;
}

TEST(CaptureProcessTest, TheFirstCtrlCWritesTheFile) { RunChild(L"TheFirstWritesTheFile"); }

TEST(CaptureProcessTest, TheSecondCtrlCLeavesNoFile) { RunChild(L"TheSecondLeavesNoFile"); }

TEST(CaptureProcessTest, AClosedConsoleEndsTheSessionsAndLeavesNoFile) {
  const ScopedTempDir folder;
  ScopedConsole console;
  QiProcess qi(CaptureTo(folder.path() / L"mock.csv"), &console);
  ASSERT_TRUE(qi.Prints(kRecording, kBound)) << qi.output();
  console.Close();
  EXPECT_TRUE(qi.Ends(kBound).has_value()) << qi.output();
  EXPECT_EQ(qi.Sessions(), 0U);
  EXPECT_TRUE(FilesIn(folder).empty());
}

TEST(CaptureProcessTest, TheNextRunStopsTheSessionsOfAKilledOne) {
  QiProcess killed(L"capture");
  ASSERT_TRUE(killed.Prints(kRecording, kBound)) << killed.output();
  killed.Kill();
  ASSERT_EQ(killed.Sessions(), 2U) << "real-time sessions outlive their process";
  QiProcess next(L"capture --seconds 1");
  EXPECT_EQ(next.Ends(kBound), std::optional<DWORD>(0)) << next.output();
  EXPECT_EQ(killed.Sessions(), 0U);
  EXPECT_EQ(next.Sessions(), 0U);
}

}  // namespace
}  // namespace qi::cli
