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
#include "qi/native/folders.h"
#include "qi/native/system_info.h"
#include "qi/test_support/fake_run_user.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::settings {
namespace {

namespace fs = std::filesystem;
using test_support::FakeRunUser;
using test_support::ScopedTempDir;
using test_support::UnelevatedUser;

constexpr std::uint32_t kMockError = 2;
constexpr std::uint32_t kInvalidOwner = 1307;  // ERROR_INVALID_OWNER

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
  const auto location =
      ChooseLocation(exe.path().wstring(), local.path().wstring(), UnelevatedUser());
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
    const auto location = ChooseLocation(exe.path().wstring(), NoFolder(), UnelevatedUser());
    ASSERT_TRUE(location) << location.error().error.ToString();
    EXPECT_TRUE((*location)->portable());
    EXPECT_EQ(fs::path((*location)->folder()), exe.path());
    EXPECT_TRUE((*location)->Hold(Create::kNo));
  }
}

TEST(LocationTest, AMarkerFolderIsNotAMarker) {
  const ScopedTempDir exe;
  const ScopedTempDir local;
  fs::create_directory(exe.path() / L"portable.txt");
  const auto location =
      ChooseLocation(exe.path().wstring(), local.path().wstring(), UnelevatedUser());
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
  const InstalledLocation location(local.path().wstring(), exe.path().wstring(), UnelevatedUser());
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
    const InstalledLocation location(local.wstring(), exe.path().wstring(), UnelevatedUser());
    const Result<native::HeldDirectory> held = location.Hold(Create::kIfMissing);
    ASSERT_FALSE(held);
    EXPECT_EQ(held.error().code(), 161U);  // ERROR_BAD_PATHNAME
    EXPECT_FALSE(fs::exists(local / L"QInternals"));
  }
  // A sibling of the executable's folder is fine.
  const ScopedTempDir other;
  const InstalledLocation location(other.path().wstring(), exe.path().wstring(), UnelevatedUser());
  EXPECT_TRUE(location.Hold(Create::kIfMissing));
}

// Local application data that is the executable's parent: the settings folder would be the
// executable's folder itself.
TEST(LocationTest, InstalledModeRefusesASettingsFolderThatIsTheExecutablesFolder) {
  const ScopedTempDir root;
  const fs::path exe = root.path() / L"QInternals";
  fs::create_directory(exe);
  const InstalledLocation location(root.path().wstring(), exe.wstring(), UnelevatedUser());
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
  const InstalledLocation installed(local.path().wstring(), current.wstring(), UnelevatedUser());
  const Result<native::HeldDirectory> held = installed.Hold(Create::kIfMissing);
  ASSERT_TRUE(held) << held.error().ToString();
  EXPECT_TRUE(fs::equivalent(held->path(), local.path() / L"QInternals"));

  const PortableLocation portable(current.wstring());
  const Result<native::HeldDirectory> portable_held = portable.Hold(Create::kNo);
  ASSERT_TRUE(portable_held) << portable_held.error().ToString();
  EXPECT_TRUE(fs::equivalent(portable_held->path(), target));

  // The guard compares against the target: local application data inside it is refused.
  const InstalledLocation inside(target.wstring(), current.wstring(), UnelevatedUser());
  const Result<native::HeldDirectory> refused = inside.Hold(Create::kIfMissing);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code(), 161U);  // ERROR_BAD_PATHNAME
  fs::remove(current);                      // The junction, not its target.
}

TEST(LocationTest, InstalledModeNeedsLocalAppData) {
  const ScopedTempDir exe;
  const auto location = ChooseLocation(exe.path().wstring(), NoFolder(), UnelevatedUser());
  ASSERT_FALSE(location);
  EXPECT_EQ(location.error().error.code(), kMockError);
  EXPECT_TRUE(location.error().unusable_folder.empty());
  EXPECT_FALSE(ChooseLocation(exe.path().wstring(), std::wstring(), UnelevatedUser()));
}

// A run as administrator, or one that may be: a folder outside the profile that is not the user's
// is refused, and nothing is made in it.
TEST(LocationTest, AnElevatedRunRefusesAFolderThatIsNotTheUsers) {
  const Result<bool> unknown = std::unexpected(Error::Win32(kMockError, L"mock elevation"));
  const ScopedTempDir profile;
  const Result<std::wstring> known = profile.path().wstring();
  const Result<bool> no_owner = std::unexpected(Error::Win32(kMockError, L"mock owner"));
  for (const Result<bool>& elevated : {Result<bool>(true), unknown}) {
    for (const Result<std::wstring>& folder : {known, NoFolder()}) {
      for (const Result<bool>& owns : {Result<bool>(false), no_owner}) {
        const ScopedTempDir exe;
        const ScopedTempDir local;
        const auto user = std::make_shared<FakeRunUser>();
        user->elevated = elevated;
        user->profile = folder;
        user->owns = owns;
        const auto location = ChooseLocation(exe.path().wstring(), local.path().wstring(), user);
        ASSERT_FALSE(location);
        EXPECT_EQ(location.error().error.code(), kInvalidOwner);
        EXPECT_EQ(location.error().unusable_folder, local.path().wstring());
        EXPECT_TRUE(location.error().not_of_user);
        EXPECT_TRUE(fs::equivalent(user->owner_of, local.path())) << "asked of the held folder";
        EXPECT_TRUE(fs::is_empty(local.path()));
      }
    }
  }
}

TEST(LocationTest, AnElevatedRunUsesAFolderOfTheUser) {
  const ScopedTempDir exe;
  const ScopedTempDir profile;
  const fs::path local = profile.path() / L"mock local";
  fs::create_directory(local);
  const auto inside = std::make_shared<FakeRunUser>();
  inside->elevated = true;
  inside->profile = profile.path().wstring();
  const auto in_profile = ChooseLocation(exe.path().wstring(), local.wstring(), inside);
  ASSERT_TRUE(in_profile) << in_profile.error().error.ToString();
  EXPECT_TRUE((*in_profile)->Hold(Create::kIfMissing));
  EXPECT_TRUE(fs::is_directory(local / L"QInternals"));

  const ScopedTempDir moved;
  const auto owner = std::make_shared<FakeRunUser>();
  owner->elevated = true;
  owner->profile = profile.path().wstring();
  owner->owns = true;
  const auto owned = ChooseLocation(exe.path().wstring(), moved.path().wstring(), owner);
  ASSERT_TRUE(owned) << owned.error().error.ToString();
  EXPECT_TRUE((*owned)->Hold(Create::kIfMissing));
  EXPECT_TRUE(fs::is_directory(moved.path() / L"QInternals"));
}

// Another folder can have the path by then.
TEST(LocationTest, AnElevatedRunLooksAtTheFolderAtEachHold) {
  const ScopedTempDir exe;
  const ScopedTempDir local;
  const auto user = std::make_shared<FakeRunUser>();
  user->elevated = true;
  user->owns = true;
  const auto location = ChooseLocation(exe.path().wstring(), local.path().wstring(), user);
  ASSERT_TRUE(location) << location.error().error.ToString();
  user->owns = false;
  for (const auto& same : {(*location)->Clone(), (*location)->Clone()->Clone()}) {
    const Result<native::HeldDirectory> held = same->Hold(Create::kIfMissing);
    ASSERT_FALSE(held);
    EXPECT_EQ(held.error().code(), kInvalidOwner);
  }
  EXPECT_TRUE(fs::is_empty(local.path()));
}

TEST(LocationTest, AFolderThatCannotBeOpenedIsNotUsedElevated) {
  const ScopedTempDir exe;
  const ScopedTempDir dir;
  const std::wstring missing = (dir.path() / L"missing").wstring();
  const auto user = std::make_shared<FakeRunUser>();
  EXPECT_TRUE(ChooseLocation(exe.path().wstring(), missing, user)) << "not looked at";
  user->elevated = true;
  const auto location = ChooseLocation(exe.path().wstring(), missing, user);
  ASSERT_FALSE(location);
  EXPECT_EQ(location.error().unusable_folder, missing);
  EXPECT_FALSE(location.error().not_of_user) << "not opened";
  EXPECT_TRUE(fs::is_empty(dir.path()));
}

TEST(LocationTest, OnlyAnElevatedInstalledRunIsAskedAboutTheFolder) {
  const ScopedTempDir exe;
  const ScopedTempDir local;
  const auto user = std::make_shared<FakeRunUser>();
  const auto installed = ChooseLocation(exe.path().wstring(), local.path().wstring(), user);
  ASSERT_TRUE(installed);
  EXPECT_TRUE((*installed)->Hold(Create::kIfMissing));
  EXPECT_EQ(user->asked, 0);

  user->elevated = true;
  std::ofstream(exe.path() / kPortableMarker).close();
  const auto portable = ChooseLocation(exe.path().wstring(), local.path().wstring(), user);
  ASSERT_TRUE(portable);
  EXPECT_TRUE((*portable)->portable());
  EXPECT_TRUE((*portable)->Hold(Create::kIfMissing));
  EXPECT_EQ(user->asked, 0);
}

TEST(LocationTest, ThisProcessSelectsALocation) {
  // The test executable's folder holds no marker.
  const auto location = SelectLocation();
  ASSERT_TRUE(location) << location.error().error.ToString();
  EXPECT_FALSE((*location)->portable());
  EXPECT_TRUE((*location)->folder().ends_with(L"\\QInternals"));
}

// The user's folder, whatever the program that started this one put in the environment.
TEST(LocationTest, TheEnvironmentDoesNotChooseTheFolder) {
  const auto before = SelectLocation();
  ASSERT_TRUE(before) << before.error().error.ToString();
  const ScopedTempDir other;
  const MockLocalAppData mock(other.path().wstring());
  const auto location = SelectLocation();
  ASSERT_TRUE(location) << location.error().error.ToString();
  EXPECT_EQ((*location)->folder(), (*before)->folder());
}

}  // namespace
}  // namespace qi::settings
