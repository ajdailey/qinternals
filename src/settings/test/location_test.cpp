#include "qi/settings/location.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/system_info.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::settings {
namespace {

namespace fs = std::filesystem;
using test_support::ScopedTempDir;

constexpr std::uint32_t kMockError = 2;

[[nodiscard]] Result<std::wstring> NoFolder() {
  return std::unexpected(Error::Win32(kMockError, L"mock local application data"));
}

// %LOCALAPPDATA% set to `value` for the life of the object.
class MockLocalAppData {
 public:
  explicit MockLocalAppData(const std::wstring& value) { EXPECT_TRUE(Set(value)); }
  MockLocalAppData(const MockLocalAppData&) = delete;
  MockLocalAppData& operator=(const MockLocalAppData&) = delete;
  MockLocalAppData(MockLocalAppData&&) = delete;
  MockLocalAppData& operator=(MockLocalAppData&&) = delete;
  ~MockLocalAppData() { static_cast<void>(Set(previous_)); }

 private:
  static constexpr const wchar_t* kName = L"LOCALAPPDATA";

  [[nodiscard]] static bool Set(const std::wstring& value) noexcept {
    return SetEnvironmentVariableW(kName, value.empty() ? nullptr : value.c_str()) != FALSE;
  }

  std::wstring previous_ = native::EnvironmentVariable(kName).value_or(std::wstring());
};

TEST(LocationTest, NoMarkerChoosesTheInstalledFolder) {
  const ScopedTempDir exe;
  const ScopedTempDir local;
  const auto location = ChooseLocation(exe.path().wstring(), local.path().wstring());
  ASSERT_TRUE(location);
  EXPECT_FALSE((*location)->portable());
  EXPECT_EQ(fs::path((*location)->folder()), local.path() / L"QInternals");
  EXPECT_FALSE(fs::exists((*location)->folder()));
  EXPECT_FALSE((*location)->Hold(Create::kNo));
  EXPECT_FALSE(fs::exists((*location)->folder()));
  const Result<native::HeldDirectory> held = (*location)->Hold(Create::kIfMissing);
  ASSERT_TRUE(held) << held.error().ToString();
  EXPECT_TRUE(fs::equivalent(held->path(), local.path() / L"QInternals"));
  EXPECT_TRUE((*location)->Hold(Create::kNo));
}

TEST(LocationTest, EitherMarkerChoosesTheExecutableFolder) {
  for (const wchar_t* marker : {L"portable.txt", L"qinternals.conf"}) {
    const ScopedTempDir exe;
    std::ofstream(exe.path() / marker).close();
    const auto location = ChooseLocation(exe.path().wstring(), NoFolder());
    ASSERT_TRUE(location) << location.error().ToString();
    EXPECT_TRUE((*location)->portable());
    EXPECT_EQ(fs::path((*location)->folder()), exe.path());
    EXPECT_TRUE((*location)->Hold(Create::kNo));
  }
}

TEST(LocationTest, AMarkerFolderIsNotAMarker) {
  const ScopedTempDir exe;
  const ScopedTempDir local;
  fs::create_directory(exe.path() / L"portable.txt");
  const auto location = ChooseLocation(exe.path().wstring(), local.path().wstring());
  ASSERT_TRUE(location);
  EXPECT_FALSE((*location)->portable());
}

TEST(LocationTest, AJunctionAsTheInstalledFolderIsRefused) {
  const ScopedTempDir local;
  const ScopedTempDir target;
  const fs::path link = local.path() / L"QInternals";
  // mklink /J needs no elevation.
  const std::wstring command = std::format(L"cmd.exe /d /c mklink /J \"{}\" \"{}\" >nul",
                                           link.wstring(), target.path().wstring());
  ASSERT_EQ(_wsystem(command.c_str()), 0);
  const ScopedTempDir exe;
  const InstalledLocation location(local.path().wstring(), exe.path().wstring());
  for (const Create create : {Create::kNo, Create::kIfMissing}) {
    const Result<native::HeldDirectory> held = location.Hold(create);
    ASSERT_FALSE(held);
    EXPECT_EQ(held.error().code(), 4395U);  // ERROR_REPARSE_POINT_ENCOUNTERED
  }
  fs::remove(link);  // The junction, not its target.
}

TEST(LocationTest, InstalledModeRefusesTheExecutablesFolderBeforeCreatingAnything) {
  const ScopedTempDir exe;
  for (const fs::path& local : {exe.path(), exe.path() / L"profile"}) {
    fs::create_directories(local);
    const InstalledLocation location(local.wstring(), exe.path().wstring());
    const Result<native::HeldDirectory> held = location.Hold(Create::kIfMissing);
    ASSERT_FALSE(held);
    EXPECT_EQ(held.error().code(), 161U);  // ERROR_BAD_PATHNAME
    EXPECT_FALSE(fs::exists(local / L"QInternals"));
  }
  // A sibling of the executable's folder is fine.
  const ScopedTempDir other;
  const InstalledLocation location(other.path().wstring(), exe.path().wstring());
  EXPECT_TRUE(location.Hold(Create::kIfMissing));
}

// Local application data that is the executable's parent: the settings folder would be the
// executable's folder itself.
TEST(LocationTest, InstalledModeRefusesASettingsFolderThatIsTheExecutablesFolder) {
  const ScopedTempDir root;
  const fs::path exe = root.path() / L"QInternals";
  fs::create_directory(exe);
  const InstalledLocation location(root.path().wstring(), exe.wstring());
  for (const Create create : {Create::kNo, Create::kIfMissing}) {
    const Result<native::HeldDirectory> held = location.Hold(create);
    ASSERT_FALSE(held);
    EXPECT_EQ(held.error().code(), 161U);  // ERROR_BAD_PATHNAME
  }
  EXPECT_TRUE(fs::is_empty(exe));
}

// An executable folder reached through a junction (a package manager's current link): installed
// mode compares against its target and accepts local application data elsewhere; portable mode
// holds the target.
TEST(LocationTest, AJunctionedExecutableFolderWorksInBothModes) {
  const ScopedTempDir dir;
  const ScopedTempDir local;
  const fs::path target = dir.path() / L"1.0";
  const fs::path current = dir.path() / L"current";
  fs::create_directory(target);
  // mklink /J needs no elevation.
  const std::wstring command = std::format(L"cmd.exe /d /c mklink /J \"{}\" \"{}\" >nul",
                                           current.wstring(), target.wstring());
  ASSERT_EQ(_wsystem(command.c_str()), 0);
  const InstalledLocation installed(local.path().wstring(), current.wstring());
  const Result<native::HeldDirectory> held = installed.Hold(Create::kIfMissing);
  ASSERT_TRUE(held) << held.error().ToString();
  EXPECT_TRUE(fs::equivalent(held->path(), local.path() / L"QInternals"));

  const PortableLocation portable(current.wstring());
  const Result<native::HeldDirectory> portable_held = portable.Hold(Create::kNo);
  ASSERT_TRUE(portable_held) << portable_held.error().ToString();
  EXPECT_TRUE(fs::equivalent(portable_held->path(), target));

  // The guard compares against the target: local application data inside it is refused.
  const InstalledLocation inside(target.wstring(), current.wstring());
  const Result<native::HeldDirectory> refused = inside.Hold(Create::kIfMissing);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code(), 161U);  // ERROR_BAD_PATHNAME
  fs::remove(current);                      // The junction, not its target.
}

TEST(LocationTest, InstalledModeNeedsLocalAppData) {
  const ScopedTempDir exe;
  const auto location = ChooseLocation(exe.path().wstring(), NoFolder());
  ASSERT_FALSE(location);
  EXPECT_EQ(location.error().code(), kMockError);
  EXPECT_FALSE(ChooseLocation(exe.path().wstring(), std::wstring()));
}

TEST(LocationTest, ThisProcessSelectsALocation) {
  // The test executable's folder holds no marker.
  const auto location = SelectLocation();
  ASSERT_TRUE(location) << location.error().ToString();
  EXPECT_FALSE((*location)->portable());
  EXPECT_TRUE((*location)->folder().ends_with(L"\\QInternals"));
}

// The user's folder, whatever the program that started this one put in the environment.
TEST(LocationTest, TheEnvironmentDoesNotChooseTheFolder) {
  const auto before = SelectLocation();
  ASSERT_TRUE(before) << before.error().ToString();
  const ScopedTempDir other;
  const MockLocalAppData mock(other.path().wstring());
  const auto location = SelectLocation();
  ASSERT_TRUE(location) << location.error().ToString();
  EXPECT_EQ((*location)->folder(), (*before)->folder());
}

}  // namespace
}  // namespace qi::settings
