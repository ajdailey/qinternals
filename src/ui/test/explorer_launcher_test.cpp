// MakeLauncher's choice, and what ExplorerLauncher opens: with the desktop's rights, also from an
// elevated test run. The program it opens is cmd.exe, through a mock URL scheme of this user that
// the test registers and removes.

#include "qi/ui/explorer_launcher.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/elevation.h"
#include "qi/services/launcher.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/ui/win32_launcher.h"

namespace qi::ui {
namespace {

constexpr std::chrono::seconds kBound{30};
constexpr std::chrono::milliseconds kPoll{20};

// The scheme qi-mock-<pid>: for this user, which runs `command`.
class MockScheme {
 public:
  explicit MockScheme(const std::wstring& command)
      : name_(std::format(L"qi-mock-{}", GetCurrentProcessId())),
        key_(LR"(Software\Classes\)" + name_) {
    Set(key_, nullptr, L"URL:QInternals mock");
    Set(key_, L"URL Protocol", L"");
    Set(key_ + LR"(\shell\open\command)", nullptr, command);
  }
  MockScheme(const MockScheme&) = delete;
  MockScheme& operator=(const MockScheme&) = delete;
  MockScheme(MockScheme&&) = delete;
  MockScheme& operator=(MockScheme&&) = delete;
  ~MockScheme() {
    if (RegDeleteTreeW(HKEY_CURRENT_USER, key_.c_str()) != LSTATUS{ERROR_SUCCESS}) {
      static_cast<void>(std::fputs("the mock URL scheme was not removed\n", stderr));
    }
  }

  [[nodiscard]] std::wstring Url() const { return name_ + L":mock"; }

 private:
  static void Set(const std::wstring& key, const wchar_t* value, const std::wstring& text) {
    EXPECT_EQ(RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), value, REG_SZ, text.c_str(),
                              static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t))),
              LSTATUS{ERROR_SUCCESS});
  }

  std::wstring name_;
  std::wstring key_;
};

TEST(ExplorerLauncherTest, OnlyARunWithoutAdministratorRightsStartsProgramsItself) {
  const auto direct = [](const Result<bool>& elevated) {
    const std::shared_ptr<services::Launcher> launcher = MakeLauncher(elevated);
    return dynamic_cast<const Win32Launcher*>(launcher.get()) != nullptr;
  };
  EXPECT_TRUE(direct(false));
  EXPECT_FALSE(direct(true));
  EXPECT_FALSE(direct(std::unexpected(Error::Win32(ERROR_ACCESS_DENIED, L"mock elevation"))));
}

TEST(ExplorerLauncherTest, WhatItOpensRunsWithTheDesktopsRights) {
  const Result<native::Elevation> elevation = native::QueryElevation();
  ASSERT_TRUE(elevation) << elevation.error().ToString();
  if (!elevation->elevated) {
    GTEST_SKIP() << "not elevated: a program started directly has the desktop's rights too";
  }
  constexpr const char* kMedium =
      "S-1-16-8192";  // The integrity of a program that is not elevated.
  const test_support::ScopedTempDir dir;
  const std::filesystem::path groups = dir.path() / L"groups.txt";
  const std::wstring part = (dir.path() / L"part.txt").wstring();
  // Moved once it is whole: the test reads it when it is there.
  const MockScheme scheme(
      std::format(LR"(cmd.exe /d /c "whoami /groups > "{}" & move /y "{}" "{}"")", part, part,
                  groups.wstring()));
  const Result<void> opened = ExplorerLauncher().Open(scheme.Url());
  ASSERT_TRUE(opened) << opened.error().ToString();
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (!std::filesystem::exists(groups) && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  std::ifstream file(groups);
  ASSERT_TRUE(file.is_open()) << "nothing was opened";
  const std::string text{std::istreambuf_iterator<char>(file), {}};
  EXPECT_TRUE(text.contains(kMedium)) << text;
}

TEST(ExplorerLauncherTest, APathThatCannotBeQuotedIsRefused) {
  for (const wchar_t* path : {L"", LR"(C:\mock\a" /b "c.txt)"}) {
    const Result<void> shown = ExplorerLauncher().ShowInFolder(path);
    ASSERT_FALSE(shown) << path;
    EXPECT_EQ(shown.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_NAME)) << path;
  }
}

}  // namespace
}  // namespace qi::ui
