// The debug log file through the qi-log writer: attach with the pending lines first, the
// owner-only logs folder and a junction refused, the file name while another log holds it, the
// roll and a failed roll, a failed write, also with a newer attach queued, pruning, and the handle
// count.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/log/log.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "written_log.h"

namespace qi::log {
namespace {

namespace fs = std::filesystem;
using test_support::HandleCountGuard;
using test_support::ScopedTempDir;
using test_util::FakeLogFiles;
using test_util::Hold;
using test_util::WrittenLog;

constexpr std::uint64_t kSmallRoll = 4096;
constexpr std::optional<std::int64_t> kUnchanged = 0;
constexpr std::uint64_t kFileTimeTicksPerDay = 864'000'000'000ULL;
constexpr unsigned kHighShift = 32;
constexpr int kMaxLines = 1000;
constexpr int kFailedRollLines = 200;
constexpr std::size_t kLineText = 60;  // About 100 bytes a line with its prefix.
constexpr std::uint64_t kLineSlack = 200;

[[nodiscard]] std::string ReadAll(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

[[nodiscard]] std::size_t CountContaining(const std::vector<std::wstring>& lines,
                                          std::wstring_view text) {
  return static_cast<std::size_t>(std::ranges::count_if(
      lines, [text](const std::wstring& line) { return line.find(text) != std::wstring::npos; }));
}

// Writes INFO lines of about 100 bytes, each written before the next, until `rolled` exists or
// 1,000 lines are written.
void WriteUntilRolled(WrittenLog& written, const fs::path& rolled) {
  for (int i = 0; i < kMaxLines && !fs::exists(rolled); ++i) {
    written.log().Write(LogLevel::kInfo, L"test", std::wstring(kLineText, L'r'));
    written.Flush();
  }
}

// A suspended cmd.exe, terminated and closed at the end of the scope: a live process whose id a
// test can use.
class LiveProcess {
 public:
  LiveProcess() {
    std::wstring command = L"cmd.exe /c exit";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                       CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                       &info) != 0) {
      process_.reset(info.hProcess);
      thread_.reset(info.hThread);
      id_ = info.dwProcessId;
    }
  }
  LiveProcess(const LiveProcess&) = delete;
  LiveProcess& operator=(const LiveProcess&) = delete;
  LiveProcess(LiveProcess&&) = delete;
  LiveProcess& operator=(LiveProcess&&) = delete;
  ~LiveProcess() {
    if (process_) {
      static_cast<void>(TerminateProcess(process_.get(), 0));
    }
  }

  [[nodiscard]] DWORD id() const noexcept { return id_; }

 private:
  wil::unique_handle process_;
  wil::unique_handle thread_;
  DWORD id_ = 0;
};

// Sets the last write time of `path` to `days` days ago.
void Age(const fs::path& path, int days) {
  const wil::unique_hfile file(CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  ASSERT_TRUE(file);
  FILETIME now{};
  GetSystemTimeAsFileTime(&now);
  const std::uint64_t ticks =
      ((std::uint64_t{now.dwHighDateTime} << kHighShift) | now.dwLowDateTime) -
      static_cast<std::uint64_t>(days) * kFileTimeTicksPerDay;
  const FILETIME old{.dwLowDateTime = static_cast<DWORD>(ticks),
                     .dwHighDateTime = static_cast<DWORD>(ticks >> kHighShift)};
  ASSERT_NE(SetFileTime(file.get(), nullptr, nullptr, &old), 0);
}

void Touch(const fs::path& path) { std::ofstream(path, std::ios::binary) << "x"; }

TEST(LogFileTest, AttachWritesThePendingLinesFirstInAnOwnerOnlyFolder) {
  const ScopedTempDir dir;
  const fs::path logs = dir.path() / L"logs";
  std::wstring path;
  {
    WrittenLog written({});
    Log& log = written.log();
    log.Write(LogLevel::kDebug, L"test", L"before-attach");
    const Result<std::wstring> attached = log.AttachFile(Hold(dir.path()), L"qi");
    ASSERT_TRUE(attached) << attached.error().ToString();
    path = *attached;
    EXPECT_EQ(fs::path(path), logs / L"qi.log");
    EXPECT_EQ(log.FilePath(), path);
    log.Write(LogLevel::kDebug, L"test", L"after-attach");
    log.Write(LogLevel::kTrace, L"test", L"trace-line");
  }
  const std::string text = ReadAll(path);
  const std::size_t before = text.find("test - before-attach\r\n");
  const std::size_t attached = text.find("log - debug log file ");
  const std::size_t after = text.find("test - after-attach\r\n");
  ASSERT_NE(before, std::string::npos) << text;
  ASSERT_NE(attached, std::string::npos) << text;
  ASSERT_NE(after, std::string::npos) << text;
  EXPECT_LT(before, attached);
  EXPECT_LT(attached, after);
  EXPECT_EQ(text.find("trace-line"), std::string::npos);
  EXPECT_TRUE(native::HasOwnerOnlyAcl(logs.wstring()).value_or(false));
}

TEST(LogFileTest, AJunctionAsTheLogsFolderIsRefused) {
  const ScopedTempDir dir;
  const fs::path target = dir.path() / L"target";
  const fs::path logs = dir.path() / L"logs";
  fs::create_directory(target);
  // mklink /J needs no elevation.
  const std::wstring command =
      std::format(L"cmd.exe /d /c mklink /J \"{}\" \"{}\" >nul", logs.wstring(), target.wstring());
  ASSERT_EQ(_wsystem(command.c_str()), 0);
  ASSERT_TRUE(fs::is_symlink(logs) || fs::exists(logs));
  const Result<bool> before = native::HasOwnerOnlyAcl(target.wstring());
  WrittenLog written({});
  const Result<std::wstring> path = written.log().AttachFile(Hold(dir.path()), L"qi");
  ASSERT_FALSE(path);
  EXPECT_EQ(path.error().code(), static_cast<std::uint32_t>(ERROR_REPARSE_POINT_ENCOUNTERED));
  EXPECT_EQ(native::HasOwnerOnlyAcl(target.wstring()).value_or(true), before.value_or(true));
  EXPECT_FALSE(fs::exists(target / L"qi.log"));
  fs::remove(logs);  // The junction, not its target.
}

// Renaming the attached logs folder, or the settings folder above it (the first step of putting a
// junction in its place), fails while the log holds `logs`, and succeeds after the detach. The
// files are the fake seam's, so no open file under `logs` refuses the renames: only the hold does.
TEST(LogFileTest, TheLogsAndSettingsFoldersRefuseRenameWhileAttached) {
  const ScopedTempDir dir;
  const fs::path settings = dir.path() / L"QInternals";
  fs::create_directory(settings);
  {
    WrittenLog written({.files = std::make_shared<FakeLogFiles>(
                            FakeLogFiles::Mode::kFail, std::numeric_limits<std::size_t>::max())});
    ASSERT_TRUE(written.log().AttachFile(Hold(settings), L"qi"));
    written.Flush();
    EXPECT_EQ(MoveFileExW((settings / L"logs").c_str(), (settings / L"moved").c_str(), 0), 0);
    EXPECT_EQ(MoveFileExW(settings.c_str(), (dir.path() / L"moved").c_str(), 0), 0);
    EXPECT_TRUE(fs::is_directory(settings / L"logs"));
  }
  EXPECT_NE(MoveFileExW(settings.c_str(), (dir.path() / L"moved").c_str(), 0), 0);
}

TEST(LogFileTest, TraceLevelReachesTheFile) {
  const ScopedTempDir dir;
  std::wstring path;
  {
    WrittenLog written({.debug_level = LogLevel::kTrace});
    const Result<std::wstring> attached = written.log().AttachFile(Hold(dir.path()), L"qi");
    ASSERT_TRUE(attached);
    path = *attached;
    written.log().Write(LogLevel::kTrace, L"test", L"trace-line");
  }
  EXPECT_NE(ReadAll(path).find("trace-line"), std::string::npos);
}

TEST(LogFileTest, ASecondProcessLogUsesItsProcessIdName) {
  const ScopedTempDir dir;
  WrittenLog first({});
  WrittenLog second({});
  ASSERT_TRUE(first.log().AttachFile(Hold(dir.path()), L"qi"));
  const Result<std::wstring> path = second.log().AttachFile(Hold(dir.path()), L"qi");
  ASSERT_TRUE(path) << path.error().ToString();
  EXPECT_EQ(fs::path(*path).filename(), std::format(L"qi-{}.log", GetCurrentProcessId()));
}

TEST(LogFileTest, RollsAtTheSizeBoundary) {
  const ScopedTempDir dir;
  const fs::path logs = dir.path() / L"logs";
  std::vector<std::wstring> recent;
  {
    WrittenLog written({.roll_bytes = kSmallRoll});
    ASSERT_TRUE(written.log().AttachFile(Hold(dir.path()), L"qi"));
    WriteUntilRolled(written, logs / L"qi.log.1");
    ASSERT_TRUE(fs::exists(logs / L"qi.log.1"));
    // The roll follows the write that reached the size, so .1 holds at least kSmallRoll bytes.
    EXPECT_GE(fs::file_size(logs / L"qi.log.1"), kSmallRoll);
    EXPECT_LT(fs::file_size(logs / L"qi.log.1"), kSmallRoll + kLineSlack);
    written.log().Write(LogLevel::kInfo, L"test", L"after-roll");
    written.Flush();
    recent = written.log().RecentLines();
  }
  EXPECT_NE(ReadAll(logs / L"qi.log").find("after-roll"), std::string::npos);
  EXPECT_EQ(CountContaining(recent, L"WARN"), 0U);
}

TEST(LogFileTest, AFailedRollKeepsAppendingWithOneWarning) {
  const ScopedTempDir dir;
  const fs::path logs = dir.path() / L"logs";
  const fs::path file = logs / L"qi.log";
  WrittenLog written({.roll_bytes = kSmallRoll});
  Log& log = written.log();
  ASSERT_TRUE(log.AttachFile(Hold(dir.path()), L"qi"));
  {
    // Another program reading the file without delete sharing: the move to .1 fails.
    const wil::unique_hfile reader(CreateFileW(file.c_str(), GENERIC_READ,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(reader);
    for (int i = 0; i < kFailedRollLines; ++i) {
      log.Write(LogLevel::kInfo, L"test", std::wstring(kLineText, L'r'));
    }
    written.Flush();
    EXPECT_FALSE(fs::exists(logs / L"qi.log.1"));
    EXPECT_GT(fs::file_size(file), 3 * kSmallRoll);
    EXPECT_EQ(CountContaining(log.RecentLines(), L"not rolled"), 1U);
    EXPECT_EQ(log.FilePath(), file.wstring());
  }
  // Retried kSmallRoll bytes after the failure.
  WriteUntilRolled(written, logs / L"qi.log.1");
  EXPECT_TRUE(fs::exists(logs / L"qi.log.1"));
  EXPECT_EQ(CountContaining(log.RecentLines(), L"not rolled"), 1U);
}

TEST(LogFileTest, AFailedWriteDetachesTheFileWithAnError) {
  const ScopedTempDir dir;
  // The attach line is written; the next write fails.
  WrittenLog written({.files = std::make_shared<FakeLogFiles>(FakeLogFiles::Mode::kFail, 1)});
  Log& log = written.log();
  log.DiscardPending();
  ASSERT_TRUE(log.AttachFile(Hold(dir.path()), L"qi"));
  log.Write(LogLevel::kInfo, L"test", L"failing-line");
  written.Flush();
  EXPECT_FALSE(log.FilePath());
  EXPECT_FALSE(log.Enabled(LogLevel::kDebug));
  const std::vector<std::wstring> lines = log.RecentLines();
  ASSERT_EQ(CountContaining(lines, L"detached"), 1U);
  EXPECT_EQ(CountContaining(lines, L"ERROR ["), 1U);
}

// Debug Log File switched off and on while a write of the first file fails: that failure detaches
// the first file only, and the second gets the later lines.
TEST(LogFileTest, AFailedWriteLeavesANewerAttachAlone) {
  constexpr std::size_t kLines = 5;
  const ScopedTempDir dir;
  // The attach line is written; the next write stalls, then fails.
  const auto files = std::make_shared<FakeLogFiles>(FakeLogFiles::Mode::kStallThenFail, 1);
  WrittenLog written({.files = files});
  Log& log = written.log();
  log.DiscardPending();
  ASSERT_TRUE(log.AttachFile(Hold(dir.path()), L"qi"));
  log.Write(LogLevel::kInfo, L"test", L"failing-line");
  ASSERT_TRUE(files->WaitStalled());
  log.DetachFile();
  ASSERT_TRUE(log.AttachFile(Hold(dir.path()), L"qi"));
  files->Release();
  written.Flush();
  EXPECT_TRUE(log.FilePath());
  EXPECT_TRUE(log.Enabled(LogLevel::kDebug));
  const std::size_t before = files->writes();
  for (std::size_t i = 0; i < kLines; ++i) {
    log.Write(LogLevel::kDebug, L"test", L"later-line");
  }
  written.Flush();
  EXPECT_EQ(files->writes(), before + kLines);
}

TEST(LogFileTest, AFailedOpenLogsAnError) {
  const ScopedTempDir dir;
  WrittenLog written({});
  std::ofstream(dir.path() / L"logs") << "a file, not a folder";
  const Result<std::wstring> path = written.log().AttachFile(Hold(dir.path()), L"qi");
  ASSERT_FALSE(path);
  EXPECT_EQ(CountContaining(written.log().RecentLines(), L"debug log file not attached"), 1U);
  EXPECT_FALSE(written.log().FilePath());
}

TEST(LogFileTest, AttachPrunesOldFilesOfEndedProcessesOnly) {
  const ScopedTempDir dir;
  const fs::path logs = dir.path() / L"logs";
  ASSERT_TRUE(native::HeldDirectory::CreateOwnerOnly(Hold(dir.path()), L"logs"));
  const LiveProcess live;
  ASSERT_NE(live.id(), 0U);
  // No process has an id this large: OpenProcess fails with ERROR_INVALID_PARAMETER.
  const fs::path ended = logs / L"qi-4294967292.log";
  const fs::path ended_rolled = logs / L"qinternals-4294967292.log.1";
  const fs::path ended_recent = logs / L"qi-4294967288.log";
  const fs::path self = logs / std::format(L"qi-{}.log.1", GetCurrentProcessId());
  // A live child: running.
  const fs::path child = logs / std::format(L"qi-{}.log", live.id());
  const fs::path other = logs / L"notes-x.log";
  for (const fs::path& path : {ended, ended_rolled, ended_recent, self, child, other}) {
    Touch(path);
  }
  for (const fs::path& path : {ended, ended_rolled, self, child, other}) {
    Age(path, kPruneAgeDays + 1);
  }
  Age(ended_recent, kPruneAgeDays - 1);
  {
    WrittenLog written({});
    ASSERT_TRUE(written.log().AttachFile(Hold(dir.path()), L"qi"));
  }
  EXPECT_FALSE(fs::exists(ended));
  EXPECT_FALSE(fs::exists(ended_rolled));
  EXPECT_TRUE(fs::exists(ended_recent));
  EXPECT_TRUE(fs::exists(self));
  EXPECT_TRUE(fs::exists(child));
  EXPECT_TRUE(fs::exists(other));
}

TEST(LogFileTest, AttachRollAndDetachLeaveTheHandleCount) {
  const ScopedTempDir dir;
  const fs::path logs = dir.path() / L"logs";
  {
    // First use loads what the security, file and thread calls cache.
    fs::create_directory(dir.path() / L"warm");
    WrittenLog warm({});
    ASSERT_TRUE(warm.log().AttachFile(Hold(dir.path() / L"warm"), L"qi"));
  }
  const HandleCountGuard guard;
  {
    WrittenLog written({.roll_bytes = kSmallRoll});
    ASSERT_TRUE(written.log().AttachFile(Hold(dir.path()), L"qi"));
    WriteUntilRolled(written, logs / L"qi.log.1");
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

}  // namespace
}  // namespace qi::log
