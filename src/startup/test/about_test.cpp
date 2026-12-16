#include "qi/startup/about.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/version.h"
#include "qi/native/symbols.h"
#include "qi/settings/location.h"

namespace qi::startup {
namespace {

constexpr std::uint32_t kWindows11Build = 26300;
constexpr std::uint32_t kLtsc2021Build = 19044;
constexpr std::uint32_t kServer2022Build = 20348;
constexpr std::uint32_t kOldestBuild = 19041;
constexpr std::uint32_t kRevision = 10075;
constexpr std::size_t kLineCount = 6;

TEST(AboutTest, EditionNameDropsWindowsAndNamesWindows11) {
  EXPECT_EQ(EditionName(L"Windows 10 Pro", kWindows11Build, L"Client"), L"11 Pro");
  EXPECT_EQ(EditionName(L"Windows 10 Enterprise LTSC 2021", kLtsc2021Build, L"Client"),
            L"10 Enterprise LTSC 2021");
  EXPECT_EQ(EditionName(L"Windows Server 2022 Datacenter", kServer2022Build, L"Server"),
            L"Server 2022 Datacenter");
  EXPECT_EQ(EditionName(L"Windows 10 Pro", std::nullopt, L"Client"), L"10 Pro");
}

TEST(AboutTest, FormatsTheTitleAndEachFact) {
  const Result<AboutStrings> strings = LoadAboutStrings();
  ASSERT_TRUE(strings) << strings.error().ToString();
  const AboutInfo info{.version = L"0.1.0",
                       .edition = L"11 Pro",
                       .display_version = L"26H2",
                       .build = native::WindowsBuild{.major = 10, .build = kWindows11Build},
                       .ubr = kRevision,
                       .os_machine = native::Machine::kArm64,
                       .process_machine = native::Machine::kX64,
                       .elevated = true,
                       .debug_privilege = native::PrivilegeState::kEnabled,
                       .settings_folder = L"C:\\Users\\user\\AppData\\Local\\QInternals",
                       .portable = false,
                       .symbols = native::SymbolEngineInfo{.folder = L"C:\\q",
                                                           .dbghelp_version = L"10.0.1.2",
                                                           .symsrv_version = L"10.0.1.3",
                                                           .msdia_version = L"14.5.1.4"}};
  const std::vector<std::wstring> expected = {
      L"QInternals 0.1.0",
      L"Version: 0.1.0",
      L"Windows: 11 Pro 26H2, build 26300.10075, ARM64",
      L"Process: x64 on ARM64, elevated, SeDebugPrivilege enabled",
      L"Settings: C:\\Users\\user\\AppData\\Local\\QInternals (portable off)",
      L"Symbols: dbghelp.dll 10.0.1.2, symsrv.dll 10.0.1.3, msdia140.dll 14.5.1.4 in C:\\q"};
  EXPECT_EQ(FormatAbout(info, *strings), expected);
}

TEST(AboutTest, MissingFactsReadUnknown) {
  const Result<AboutStrings> strings = LoadAboutStrings();
  ASSERT_TRUE(strings);
  const AboutInfo info{.version = L"0.1.0", .process_machine = native::Machine::kX64};
  const std::vector<std::wstring> lines = FormatAbout(info, *strings);
  ASSERT_EQ(lines.size(), kLineCount);
  EXPECT_EQ(lines.at(2), L"Windows: unknown, build unknown, unknown");
  EXPECT_EQ(lines.at(3), L"Process: x64, unknown, unknown");
  EXPECT_EQ(lines.at(4), L"Settings: unknown (portable off)");
  EXPECT_EQ(lines.at(5), L"Symbols: unavailable: unknown");
}

TEST(AboutTest, UnavailableSymbolsShowTheReason) {
  const Result<AboutStrings> strings = LoadAboutStrings();
  ASSERT_TRUE(strings);
  constexpr std::uint32_t kModuleNotFound = 126;
  const AboutInfo info{
      .version = L"0.1.0",
      .symbols = native::SymbolEngineInfo{
          .unavailable = Error::Win32(kModuleNotFound, L"LoadLibraryExW(C:\\q\\symsrv.dll)")}};
  EXPECT_EQ(
      FormatAbout(info, *strings).back(),
      L"Symbols: unavailable: LoadLibraryExW(C:\\q\\symsrv.dll): Win32 error 126 (0x0000007E)");
}

TEST(AboutTest, QueryReadsThisSystem) {
  const settings::PortableLocation location(L"C:\\portable");
  const AboutInfo info = QueryAboutInfo(&location, nullptr);
  EXPECT_EQ(info.version, kVersion);
  ASSERT_TRUE(info.build);
  EXPECT_GE(info.build.value_or(native::WindowsBuild{}).build, kOldestBuild);
  EXPECT_TRUE(info.ubr);
  EXPECT_FALSE(info.edition.empty());
  EXPECT_FALSE(info.edition.starts_with(L"Windows "));
  EXPECT_TRUE(info.os_machine);
  EXPECT_TRUE(info.elevated);
  EXPECT_TRUE(info.debug_privilege);
  EXPECT_EQ(info.settings_folder, L"C:\\portable");
  EXPECT_TRUE(info.portable);
}

}  // namespace
}  // namespace qi::startup
