// Which images count as the system's: by the open file's final path and its owner.

#include "image_origin.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>
// aclapi.h needs windows.h first.
#include <aclapi.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "folder_security.h"
#include "known_folders.h"
#include "mount_point.h"
#include "qi/common/expected.h"
#include "qi/native/devices.h"
#include "qi/native/folders.h"
#include "qi/native/symbol_helper.h"
#include "qi/native/symbols.h"
#include "qi/native/system_info.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

namespace fs = std::filesystem;
using test_support::ValueOf;

[[nodiscard]] fs::path SystemDll() {
  return fs::path(ValueOf(WindowsDirectory()).value_or(std::wstring())) / L"System32" /
         L"ntdll.dll";
}

[[nodiscard]] fs::path ShippedDll() {
  return fs::path(ValueOf(ExecutableFolder()).value_or(std::wstring())) / kDbgHelpFile;
}

TEST(ImageOriginTest, AFileOfWindowsIsTheSystems) {
  const auto image = SymbolImage::Open(SystemDll().wstring());
  ASSERT_TRUE(image) << image.error().ToString();
  EXPECT_EQ(image->origin(), ImageOrigin::kSystem);
  const auto unknown = AsSystemFile(image->handle(), image->path(), {});
  ASSERT_TRUE(unknown) << unknown.error().ToString();
  EXPECT_FALSE(unknown->has_value()) << "no known folder";
}

// The PDB is searched in the folder of path(): where the link leads later must not matter.
TEST(ImageOriginTest, ASystemFileThroughALinkKeepsItsRealFolder) {
  const test_support::ScopedTempDir dir;
  const fs::path link = dir.path() / L"link";
  const fs::path elsewhere = dir.path() / L"elsewhere";
  fs::create_directory(link);
  fs::create_directory(elsewhere);
  ASSERT_EQ(SetMountPoint({.folder = link, .target = SystemDll().parent_path()}), ERROR_SUCCESS);
  const auto clear = wil::scope_exit([&link] { ClearMountPoint(link); });
  const auto image = SymbolImage::Open((link / SystemDll().filename()).wstring());
  ASSERT_TRUE(image) << image.error().ToString();
  EXPECT_EQ(image->origin(), ImageOrigin::kSystem);
  ClearMountPoint(link);
  ASSERT_EQ(SetMountPoint({.folder = link, .target = elsewhere}), ERROR_SUCCESS);
  const auto real = HeldDirectory::Open(SystemDll().parent_path().wstring(), FinalPath::kFollow);
  ASSERT_TRUE(real) << real.error().ToString();
  EXPECT_EQ(FolderOf(image->path()), real->path());
}

// A program opened through a link keeps the names of the PDB beside the link.
TEST(ImageOriginTest, AnotherFileThroughALinkKeepsItsPath) {
  const test_support::ScopedTempDir dir;
  const fs::path real = dir.path() / L"real";
  const fs::path link = dir.path() / L"link";
  fs::create_directory(real);
  fs::create_directory(link);
  fs::copy_file(ShippedDll(), real / L"mock.dll");
  ASSERT_EQ(SetMountPoint({.folder = link, .target = real}), ERROR_SUCCESS);
  const auto clear = wil::scope_exit([&link] { ClearMountPoint(link); });
  const std::wstring path = (link / L"mock.dll").wstring();
  const auto image = SymbolImage::Open(path);
  ASSERT_TRUE(image) << image.error().ToString();
  EXPECT_EQ(image->origin(), ImageOrigin::kOther);
  EXPECT_EQ(image->path(), path);
}

TEST(ImageOriginTest, ACopyElsewhereIsNot) {
  const test_support::ScopedTempDir dir;
  const fs::path copy = dir.path() / L"ntdll.dll";
  fs::copy_file(SystemDll(), copy);
  const auto image = SymbolImage::Open(copy.wstring());
  ASSERT_TRUE(image) << image.error().ToString();
  EXPECT_EQ(image->origin(), ImageOrigin::kOther);
}

// Users can write to some folders below Windows: there the owners decide.
TEST(ImageOriginTest, AUsersFileInAFolderOfTheSystemIsNot) {
  const test_support::ScopedTempDir dir;
  const fs::path file = dir.path() / L"mock.dll";
  fs::copy_file(ShippedDll(), file);
  const auto user = detail::ProcessUser::Query();
  ASSERT_TRUE(user) << user.error().ToString();
  // An elevated run's files can belong to the Administrators group.
  std::wstring name = file.wstring();
  ASSERT_EQ(SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                                  user->sid(), nullptr, nullptr, nullptr),
            DWORD{ERROR_SUCCESS});
  const auto image = SymbolImage::Open(name);
  ASSERT_TRUE(image) << image.error().ToString();
  const auto file_as = AsSystemFile(image->handle(), name, Known(dir.path()));
  ASSERT_TRUE(file_as) << file_as.error().ToString();
  EXPECT_FALSE(file_as->has_value());
}

// Any program that may read a folder can open it and share it with nobody.
TEST(ImageOriginTest, AFolderSharedWithNobodyIsStillFound) {
  const test_support::ScopedTempDir dir;
  const std::vector<SystemFolder> before = Known(dir.path());
  const wil::unique_hfile alone = OpenAlone(dir.path());
  ASSERT_TRUE(alone);
  EXPECT_FALSE(HeldDirectory::Open(dir.path().wstring(), FinalPath::kFollow)) << "the control";
  EXPECT_EQ(Known(dir.path()), before);
}

TEST(ImageOriginTest, AMissingFolderIsNone) {
  const test_support::ScopedTempDir dir;
  const auto missing = SystemFolderAt((dir.path() / L"missing").wstring());
  ASSERT_TRUE(missing) << missing.error().ToString();
  EXPECT_FALSE(missing->has_value());
}

// A path that cannot be compared: the volume decides whether the file could be the system's.
TEST(ImageOriginTest, AnUnclearPathFailsOnTheSystemsVolumeOnly) {
  const auto image = SymbolImage::Open(ShippedDll().wstring());
  ASSERT_TRUE(image) << image.error().ToString();
  const std::wstring volume = LR"(\\?\Volume{6d0c4b1e-0000-0000-0000-100000000000}\Mock)";
  const std::uint64_t serial = image->key().volume_serial;
  const std::vector<SystemFolder> same{{.path = volume, .volume_serial = serial}};
  EXPECT_FALSE(AsSystemFile(image->handle(), image->path(), same));
  const std::vector<SystemFolder> other{{.path = volume, .volume_serial = serial + 1}};
  const auto outside = AsSystemFile(image->handle(), image->path(), other);
  ASSERT_TRUE(outside) << outside.error().ToString();
  EXPECT_FALSE(outside->has_value());
}

TEST(ImageOriginTest, TheEnvironmentDoesNotChooseTheFolders) {
  const auto before = SystemFolders();
  ASSERT_TRUE(before) << before.error().ToString();
  EXPECT_GE(before->size(), 2U) << "Windows and Program Files";
  const test_support::ScopedTempDir dir;
  constexpr std::array kVariables{L"windir", L"SystemRoot", L"ProgramFiles", L"ProgramFiles(x86)",
                                  L"ProgramW6432"};
  std::vector<std::wstring> previous;
  previous.reserve(kVariables.size());
  for (const wchar_t* variable : kVariables) {
    previous.push_back(EnvironmentVariable(variable).value_or(std::wstring()));
  }
  const auto restore = wil::scope_exit([&kVariables, &previous] {
    auto value = previous.begin();
    for (const wchar_t* variable : kVariables) {
      SetEnvironmentVariableW(variable, value->empty() ? nullptr : value->c_str());
      ++value;
    }
  });
  for (const wchar_t* variable : kVariables) {
    ASSERT_NE(SetEnvironmentVariableW(variable, dir.path().c_str()), FALSE);
  }
  EXPECT_EQ(SystemFolders(), before);
}

}  // namespace
}  // namespace qi::native
