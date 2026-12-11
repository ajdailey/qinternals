#include "qi/native/system_info.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <string>

#include "qi/common/version.h"
#include "qi/native/scoped_privilege.h"
#include "qi/test_support/result_value.h"

namespace qi::native {
namespace {

constexpr std::int32_t kMaxOffsetMinutes = 14 * 60;
constexpr std::uint16_t kFirstYear = 2026;
constexpr unsigned kHighShift = 32;
constexpr std::uint64_t kTicksPerMillisecond = 10'000;
constexpr std::uint64_t kHalfMillisecond = 5'000;
constexpr std::int32_t kQuarterHour = 15;
constexpr std::int32_t kUtcPlusOneBias = -60;
constexpr std::int32_t kIndiaBias = -330;
constexpr std::int32_t kUsEasternBias = 300;

TEST(SystemInfoTest, EditionHasAProductNameAndRevision) {
  const Result<WindowsEdition> edition = QueryWindowsEdition();
  ASSERT_TRUE(edition) << edition.error().ToString();
  EXPECT_TRUE(edition->product_name.starts_with(L"Windows ")) << edition->product_name;
  EXPECT_FALSE(edition->installation_type.empty());
  EXPECT_TRUE(edition->ubr.has_value());
}

TEST(SystemInfoTest, OsMachineMatchesTheBuildOrRunsX64OnArm64) {
  const Result<Machine> machine = QueryOsMachine();
  ASSERT_TRUE(machine);
  if (kArchitecture == L"arm64") {
    EXPECT_EQ(*machine, Machine::kArm64);
  } else {
    EXPECT_TRUE(*machine == Machine::kX64 || *machine == Machine::kArm64);
  }
}

// The value is the signed-in user's; the test checks the read, not the mode.
TEST(SystemInfoTest, AppModeReads) { EXPECT_TRUE(QueryAppsUseDarkTheme()); }

TEST(SystemInfoTest, LocalTimeIsPlausible) {
  const LocalTime now = LocalTimeNow();
  EXPECT_GE(now.year, kFirstYear);
  EXPECT_GE(now.month, 1);
  EXPECT_LE(now.month, 12);
  EXPECT_LE(std::abs(now.offset_minutes), kMaxOffsetMinutes);
}

// A fractional millisecond east and west of UTC: truncating it would print +00:59 and +05:29.
TEST(SystemInfoTest, TheOffsetIsWholeMinutesWithAFractionalMillisecond) {
  FILETIME now{};
  GetSystemTimeAsFileTime(&now);
  const std::uint64_t ticks = (std::uint64_t{now.dwHighDateTime} << kHighShift) | now.dwLowDateTime;
  const std::uint64_t fractional = ticks - (ticks % kTicksPerMillisecond) + kHalfMillisecond;
  EXPECT_EQ(LocalTimeAt(fractional, FixedZone{kUtcPlusOneBias}).offset_minutes, -kUtcPlusOneBias);
  EXPECT_EQ(LocalTimeAt(fractional, FixedZone{kIndiaBias}).offset_minutes, -kIndiaBias);
  EXPECT_EQ(LocalTimeAt(fractional, FixedZone{kUsEasternBias}).offset_minutes, -kUsEasternBias);
  // The current zone: whole quarter hours.
  EXPECT_EQ(LocalTimeAt(fractional).offset_minutes % kQuarterHour, 0);
}

TEST(SystemInfoTest, EnvironmentVariableReadsAndReportsMissing) {
  ASSERT_NE(SetEnvironmentVariableW(L"QI_TEST_VALUE", L"value"), 0);
  EXPECT_EQ(test_support::ValueOf(EnvironmentVariable(L"QI_TEST_VALUE")), L"value");
  ASSERT_NE(SetEnvironmentVariableW(L"QI_TEST_VALUE", nullptr), 0);
  const Result<std::wstring> missing = EnvironmentVariable(L"QI_TEST_VALUE");
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code(), static_cast<std::uint32_t>(ERROR_ENVVAR_NOT_FOUND));
}

TEST(SystemInfoTest, ExecutableFolderHoldsThisExecutable) {
  const Result<std::wstring> folder = ExecutableFolder();
  ASSERT_TRUE(folder);
  EXPECT_FALSE(folder->ends_with(L"\\"));
  EXPECT_NE(GetFileAttributesW((*folder + L"\\qi_native_test.exe").c_str()),
            INVALID_FILE_ATTRIBUTES);
}

TEST(SystemInfoTest, FolderOfKeepsADriveRootsSeparator) {
  EXPECT_EQ(FolderOf(L"E:\\qi.exe"), L"E:\\");
  EXPECT_EQ(FolderOf(L"C:\\Program Files\\QInternals\\qi.exe"), L"C:\\Program Files\\QInternals");
  EXPECT_EQ(FolderOf(L"\\\\server\\share\\qi.exe"), L"\\\\server\\share");
  EXPECT_EQ(FolderOf(L"\\\\?\\C:\\qi.exe"), L"\\\\?\\C:\\");
  EXPECT_EQ(FolderOf(L"\\\\?\\Volume{0f0e0d0c-0000-0000-0000-000000000001}\\qi.exe"),
            L"\\\\?\\Volume{0f0e0d0c-0000-0000-0000-000000000001}\\");
  EXPECT_EQ(FolderOf(L"\\\\?\\Volume{0f0e0d0c-0000-0000-0000-000000000001}\\sub\\qi.exe"),
            L"\\\\?\\Volume{0f0e0d0c-0000-0000-0000-000000000001}\\sub");
  EXPECT_EQ(FolderOf(L"qi.exe"), L"");
}

TEST(SystemInfoTest, ThisProcessIsRunning) {
  EXPECT_TRUE(ProcessIsRunning(CurrentProcessId()));
  EXPECT_EQ(CurrentProcessId(), GetCurrentProcessId());
}

TEST(SystemInfoTest, DebugPrivilegeStateReads) {
  // Held only by an elevated token; enabled only inside a ScopedPrivilege or by a parent.
  const Result<PrivilegeState> state = QueryPrivilegeState(Privilege::kDebug);
  ASSERT_TRUE(state) << state.error().ToString();
  const Result<ScopedPrivilege> enabled = ScopedPrivilege::Enable(Privilege::kDebug);
  if (enabled) {
    EXPECT_EQ(test_support::ValueOf(QueryPrivilegeState(Privilege::kDebug)),
              PrivilegeState::kEnabled);
  } else {
    EXPECT_EQ(*state, PrivilegeState::kNotHeld);
  }
}

}  // namespace
}  // namespace qi::native
