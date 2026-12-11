// The shared start-up against a portable location in a scoped temp directory.

#include "qi/startup/startup.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qi/native/system_info.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::startup {
namespace {

namespace fs = std::filesystem;
using test_support::ScopedTempDir;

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

// %LOCALAPPDATA% unset for the life of the object, so no settings folder is chosen.
class NoLocalAppData {
 public:
  NoLocalAppData() { static_cast<void>(SetEnvironmentVariableW(kName, nullptr)); }
  NoLocalAppData(const NoLocalAppData&) = delete;
  NoLocalAppData& operator=(const NoLocalAppData&) = delete;
  NoLocalAppData(NoLocalAppData&&) = delete;
  NoLocalAppData& operator=(NoLocalAppData&&) = delete;
  ~NoLocalAppData() {
    static_cast<void>(SetEnvironmentVariableW(kName, value_ ? value_->c_str() : nullptr));
  }

 private:
  static constexpr const wchar_t* kName = L"LOCALAPPDATA";
  std::optional<std::wstring> value_ = [] {
    const Result<std::wstring> value = native::EnvironmentVariable(kName);
    return value ? std::optional(*value) : std::nullopt;
  }();
};

TEST(StartupTest, WithoutASettingsFolderTheLineSaysWhetherDashLIsLost) {
  const NoLocalAppData unset;
  for (const bool log_file : {true, false}) {
    log::Log log({});
    const Started started = Start({.log_file = log_file}, log, L"qi", LogFileSetting::kIgnore);
    EXPECT_FALSE(started.location);
    EXPECT_FALSE(started.log_file);
    const std::vector<std::wstring> lines = log.RecentLines();
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_NE(lines.front().find(L"no settings folder, defaults apply"), std::wstring::npos);
    EXPECT_EQ(lines.front().find(L"and no debug log file") != std::wstring::npos, log_file)
        << lines.front();
  }
}

}  // namespace
}  // namespace qi::startup
