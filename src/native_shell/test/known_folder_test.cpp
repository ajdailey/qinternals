#include "qi/native_shell/known_folder.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <filesystem>
#include <string>

#include "qi/common/expected.h"
#include "qi/native/system_info.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native_shell {
namespace {

namespace fs = std::filesystem;

TEST(KnownFolderTest, TheFolderIsThereAndTheEnvironmentDoesNotChooseIt) {
  const Result<std::wstring> before = LocalAppDataFolder();
  ASSERT_TRUE(before) << before.error().ToString();
  EXPECT_TRUE(fs::is_directory(*before)) << *before;
  const test_support::ScopedTempDir other;
  const std::wstring previous =
      native::EnvironmentVariable(L"LOCALAPPDATA").value_or(std::wstring());
  const auto restore = wil::scope_exit([&previous] {
    SetEnvironmentVariableW(L"LOCALAPPDATA", previous.empty() ? nullptr : previous.c_str());
  });
  ASSERT_TRUE(SetEnvironmentVariableW(L"LOCALAPPDATA", other.path().c_str()));
  EXPECT_EQ(LocalAppDataFolder(), before);
}

}  // namespace
}  // namespace qi::native_shell
