// The ui native-access library on this Windows build: the dark-mode ordinals probe available and
// their calls run; an older build and an unknown build report unavailable with calls that do
// nothing; the menu-bar decoder ignores other messages; the Common Controls version reads.

#include "qi/ui_native/dark_mode.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <regex>
#include <string>
#include <variant>

#include "qi/native/probes.h"
#include "qi/native/windows_build.h"
#include "qi/ui_native/menu_bar.h"

namespace qi::ui_native {
namespace {

// A message-only window of the predefined static class.
[[nodiscard]] wil::unique_hwnd MessageWindow() {
  return wil::unique_hwnd(CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                          GetModuleHandleW(nullptr), nullptr));
}

TEST(DarkModeTest, TheOrdinalsProbeAvailableOnThisBuild) {
  const auto build = native::QueryWindowsBuild();
  ASSERT_TRUE(build);
  const DarkModeProbe probe = ProbeDarkMode(*build);
  ASSERT_NE(probe.interfaces, nullptr);
  EXPECT_EQ(probe.result.interface_name, kDarkModeProbe);
  EXPECT_EQ(probe.result.status, native::ProbeStatus::kAvailable) << probe.result.reason;
  EXPECT_TRUE(probe.result.reason.empty());

  const wil::unique_hwnd window = MessageWindow();
  ASSERT_TRUE(window);
  probe.interfaces->AllowForWindow(window.get(), true);
  probe.interfaces->AllowForWindow(window.get(), false);
  probe.interfaces->SetMenuSide(true);
  probe.interfaces->SetMenuSide(false);
}

TEST(DarkModeTest, AnOlderOrUnknownBuildIsUnavailable) {
  const DarkModeProbe old = ProbeDarkMode(native::WindowsBuild{.major = 10, .build = 17763});
  ASSERT_NE(old.interfaces, nullptr);
  EXPECT_EQ(old.result.status, native::ProbeStatus::kUnavailable);
  EXPECT_EQ(old.result.reason, L"build 17763 is before 18362");
  const wil::unique_hwnd window = MessageWindow();
  old.interfaces->AllowForWindow(window.get(), true);
  old.interfaces->SetMenuSide(true);

  const DarkModeProbe unknown = ProbeDarkMode(std::nullopt);
  ASSERT_NE(unknown.interfaces, nullptr);
  EXPECT_EQ(unknown.result.status, native::ProbeStatus::kUnavailable);
  EXPECT_FALSE(unknown.result.reason.empty());
}

TEST(MenuBarTest, OtherMessagesAndANullParameterDecodeToNothing) {
  for (const UINT message : {UINT{WM_PAINT}, UINT{0x0091}, UINT{0x0092}}) {
    MSG decoded{};
    decoded.message = message;
    decoded.lParam = message == WM_PAINT ? 1 : 0;
    EXPECT_TRUE(std::holds_alternative<std::monostate>(DecodeMenuBarMessage(decoded))) << message;
  }
}

TEST(CommonControlsTest, TheVersionReads) {
  INITCOMMONCONTROLSEX init{.dwSize = sizeof(INITCOMMONCONTROLSEX), .dwICC = ICC_BAR_CLASSES};
  ASSERT_TRUE(InitCommonControlsEx(&init));
  const std::wstring version = CommonControlsVersion();
  EXPECT_TRUE(std::regex_match(version, std::wregex(LR"(\d+\.\d+\.\d+)"))) << version;
}

}  // namespace
}  // namespace qi::ui_native
