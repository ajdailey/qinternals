#include "qi/settings/location.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>

#include "qi/test_support/scoped_temp_dir.h"

namespace qi::settings {
namespace {

namespace fs = std::filesystem;
using test_support::ScopedTempDir;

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
    const auto location = ChooseLocation(exe.path().wstring(), std::nullopt);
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

// %LOCALAPPDATA% naming the executable's parent: the settings folder would be the executable's
// folder itself.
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
// mode compares against its target and accepts a %LOCALAPPDATA% elsewhere; portable mode holds the
// target.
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

  // The guard compares against the target: %LOCALAPPDATA% inside it is refused.
  const InstalledLocation inside(target.wstring(), current.wstring());
  const Result<native::HeldDirectory> refused = inside.Hold(Create::kIfMissing);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code(), 161U);  // ERROR_BAD_PATHNAME
  fs::remove(current);                      // The junction, not its target.
}

TEST(LocationTest, InstalledModeNeedsLocalAppData) {
  const ScopedTempDir exe;
  const auto location = ChooseLocation(exe.path().wstring(), std::nullopt);
  ASSERT_FALSE(location);
  EXPECT_EQ(location.error().code(), 203U);  // ERROR_ENVVAR_NOT_FOUND
  EXPECT_FALSE(ChooseLocation(exe.path().wstring(), std::wstring()));
}

TEST(LocationTest, ThisProcessSelectsALocation) {
  // The test executable's folder holds no marker.
  const auto location = SelectLocation();
  ASSERT_TRUE(location) << location.error().ToString();
  EXPECT_FALSE((*location)->portable());
  EXPECT_TRUE((*location)->folder().ends_with(L"\\QInternals"));
}

}  // namespace
}  // namespace qi::settings
