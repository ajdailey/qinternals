// The shared start-up against a portable location in a scoped temp directory.

#include "qi/startup/startup.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::startup {
namespace {

namespace fs = std::filesystem;
using test_support::ScopedTempDir;

constexpr std::uint32_t kPathNotFound = 3;     // ERROR_PATH_NOT_FOUND
constexpr std::uint32_t kInvalidOwner = 1307;  // ERROR_INVALID_OWNER

TEST(StartupTest, DashLAttachesTheFileInTheLocationsLogsFolder) {
  const ScopedTempDir dir;
  log::Log log({});
  const Started started = Start({.log_file = true}, log, L"qi", LogFileSetting::kIgnore,
                                std::make_unique<settings::PortableLocation>(dir.path().wstring()));
  ASSERT_TRUE(started.log_file);
  EXPECT_EQ(fs::path(*started.log_file), dir.path() / L"logs" / L"qi.log");
  ASSERT_TRUE(started.location);
  EXPECT_TRUE(started.location->portable());
  ASSERT_TRUE(started.store);
  log.Close();
}

TEST(StartupTest, TheLogFileSettingAttachesTheFile) {
  const ScopedTempDir dir;
  std::ofstream(dir.path() / L"qinternals.conf", std::ios::binary) << "log.file=true\n";
  log::Log log({});
  const Started started = Start({}, log, L"qinternals", LogFileSetting::kFollow,
                                std::make_unique<settings::PortableLocation>(dir.path().wstring()));
  EXPECT_TRUE(started.settings.log_file());
  ASSERT_TRUE(started.log_file);
  EXPECT_EQ(fs::path(*started.log_file).filename(), L"qinternals.log");
  log.Close();
}

TEST(StartupTest, QiIgnoresTheLogFileSetting) {
  const ScopedTempDir dir;
  std::ofstream(dir.path() / L"qinternals.conf", std::ios::binary) << "log.file=true\n";
  log::Log log({});
  const Started started = Start({}, log, L"qi", LogFileSetting::kIgnore,
                                std::make_unique<settings::PortableLocation>(dir.path().wstring()));
  EXPECT_TRUE(started.settings.log_file());
  EXPECT_FALSE(started.log_file);
  EXPECT_FALSE(log.Enabled(LogLevel::kDebug));
  EXPECT_FALSE(fs::exists(dir.path() / L"logs"));
}

TEST(StartupTest, WithoutAFileThePendingLinesAreDropped) {
  const ScopedTempDir dir;
  log::Log log({});
  const Started started = Start({}, log, L"qi", LogFileSetting::kFollow,
                                std::make_unique<settings::PortableLocation>(dir.path().wstring()));
  EXPECT_FALSE(started.log_file);
  EXPECT_FALSE(log.Enabled(LogLevel::kDebug));
  EXPECT_FALSE(fs::exists(dir.path() / L"logs"));
  ASSERT_FALSE(log.RecentLines().empty());
  EXPECT_NE(log.RecentLines().back().find(L"(portable on)"), std::wstring::npos);
}

TEST(StartupTest, WithoutASettingsFolderTheLineSaysWhetherDashLIsLost) {
  for (const bool log_file : {true, false}) {
    log::Log log({});
    const Started started = Start({.log_file = log_file}, log, L"qi", LogFileSetting::kIgnore,
                                  std::unexpected(settings::NoLocation{
                                      .error = Error::Win32(kPathNotFound, L"mock choice")}));
    EXPECT_FALSE(started.location);
    EXPECT_FALSE(started.log_file);
    const std::vector<std::wstring> lines = log.RecentLines();
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_NE(lines.front().find(L"no settings folder, defaults apply"), std::wstring::npos);
    EXPECT_EQ(lines.front().find(L"and no debug log file") != std::wstring::npos, log_file)
        << lines.front();
    EXPECT_TRUE(started.unusable_folder.empty());
  }
}

TEST(StartupTest, AFolderThatCouldNotBeOpenedIsNamedWithItsError) {
  log::Log log({});
  const Error error = Error::Win32(kPathNotFound, L"mock folder");
  const Started started =
      Start({}, log, L"qinternals", LogFileSetting::kFollow,
            std::unexpected(settings::NoLocation{.error = error, .unusable_folder = L"C:\\mock"}));
  EXPECT_EQ(started.unusable_folder, L"C:\\mock");
  EXPECT_EQ(started.folder_error, error);
}

TEST(StartupTest, AFolderARunMayNotUseIsNamedAndNothingIsWritten) {
  const ScopedTempDir dir;
  log::Log log({});
  const Started started = Start(
      {.log_file = true}, log, L"qinternals", LogFileSetting::kFollow,
      std::unexpected(settings::NoLocation{.error = Error::Win32(kInvalidOwner, L"mock folder"),
                                           .unusable_folder = dir.path().wstring(),
                                           .not_of_user = true}));
  EXPECT_FALSE(started.location);
  EXPECT_FALSE(started.store);
  EXPECT_FALSE(started.log_file);
  EXPECT_EQ(started.unusable_folder, dir.path().wstring());
  EXPECT_FALSE(started.folder_error);
  ASSERT_EQ(log.RecentLines().size(), 1U);
  EXPECT_NE(log.RecentLines().front().find(L"mock folder"), std::wstring::npos);
  EXPECT_TRUE(fs::is_empty(dir.path()));
}

}  // namespace
}  // namespace qi::startup
