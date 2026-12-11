// Light, Dark and System over the real windows: the theme chosen at start, the live switch with
// a modal open, the menu bar and tab strip read from printed pixels, the edit borders from the
// painted ones, System following an app-mode change, and GDI and USER counts flat over 50
// switches.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <dwmapi.h>
#include <gtest/gtest.h>
#include <wil/resource.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include "gui_fixture.h"
#include "qi/services/settings_service.h"
#include "qi/settings/settings.h"
#include "qi/test_support/gdi_user_count_guard.h"
#include "qi/ui/main_window.h"
#include "stall_file.h"

namespace qi::ui::test {
namespace {

using services::ThemeChoice;
constexpr int kSwitches = 50;
constexpr double kUnknown = 0.5;  // A luminance that is neither light nor dark.
constexpr std::chrono::milliseconds kSettle{20};
// Rec. 709 luma weights over 8-bit channels.
constexpr double kRed = 0.2126;
constexpr double kGreen = 0.7152;
constexpr double kBlue = 0.0722;
constexpr double kChannel = 255.0;

[[nodiscard]] bool DarkTitle(HWND window) {
  BOOL dark = FALSE;
  return SUCCEEDED(
             DwmGetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark))) &&
         dark != FALSE;
}

// The mean luminance, 0 to 1, of `rect` (client coordinates) in `window` painted by
// WM_PRINTCLIENT, or of the whole window by WM_PRINT with `nonclient`. The pixels are read from
// one copy (Pixels), so the loop makes no GDI call.
[[nodiscard]] std::optional<double> Luminance(HWND window, const RECT& rect, bool nonclient) {
  RECT frame{};
  if (nonclient) {
    static_cast<void>(GetWindowRect(window, &frame));
  } else {
    static_cast<void>(GetClientRect(window, &frame));
  }
  const SIZE size{.cx = frame.right - frame.left, .cy = frame.bottom - frame.top};
  if (size.cx <= 0 || size.cy <= 0) {
    return std::nullopt;
  }
  const wil::unique_hdc_window screen = wil::GetDC(window);
  if (!screen) {
    return std::nullopt;
  }
  const wil::unique_hdc memory(CreateCompatibleDC(screen.get()));
  const wil::unique_hbitmap bitmap(CreateCompatibleBitmap(screen.get(), size.cx, size.cy));
  if (!memory || !bitmap) {
    return std::nullopt;
  }
  {
    const auto selected = wil::SelectObject(memory.get(), bitmap.get());
    static_cast<void>(SendMessageW(
        window, nonclient ? WM_PRINT : WM_PRINTCLIENT, std::bit_cast<WPARAM>(memory.get()),
        nonclient ? (PRF_NONCLIENT | PRF_CLIENT | PRF_ERASEBKGND) : (PRF_CLIENT | PRF_ERASEBKGND)));
  }
  const Pixels pixels(bitmap.get(), size);
  double sum = 0;
  int count = 0;
  for (int y = std::max(0L, rect.top); y < std::min(size.cy, rect.bottom); ++y) {
    for (int x = std::max(0L, rect.left + 2); x < std::min(size.cx, rect.right - 2); ++x) {
      const COLORREF p = pixels.At(x, y);
      sum += ((kRed * GetRValue(p)) + (kGreen * GetGValue(p)) + (kBlue * GetBValue(p))) / kChannel;
      ++count;
    }
  }
  if (pixels.empty() || count == 0) {
    return std::nullopt;
  }
  return sum / count;
}

// The tab strip's mean luminance.
[[nodiscard]] double TabLuminance(const MainWindow& window) {
  RECT client{};
  static_cast<void>(GetClientRect(window.tabs(), &client));
  return Luminance(window.tabs(), client, false).value_or(kUnknown);
}

// The menu bar's mean luminance, printed with the frame.
[[nodiscard]] double BarLuminance(HWND window) {
  MENUBARINFO info{};
  info.cbSize = sizeof(MENUBARINFO);
  RECT frame{};
  if (GetMenuBarInfo(window, OBJID_MENU, 0, &info) == 0 || GetWindowRect(window, &frame) == 0) {
    return kUnknown;
  }
  RECT bar = info.rcBar;
  static_cast<void>(OffsetRect(&bar, -frame.left, -frame.top));
  bar.top += 2;
  bar.bottom -= 2;
  return Luminance(window, bar, true).value_or(kUnknown);
}

// The pixel at the middle of `edit`'s left border, as its WM_NCPAINT drew it (CapturedWindow);
// nullopt when the copy fails.
[[nodiscard]] std::optional<COLORREF> LeftBorder(HWND edit) {
  RECT frame{};
  static_cast<void>(GetWindowRect(edit, &frame));
  const CapturedWindow captured(edit);
  if (!captured.ok()) {
    return std::nullopt;
  }
  return captured.At(POINT{.x = frame.left, .y = frame.top + ((frame.bottom - frame.top) / 2)});
}

class ThemeTest : public GuiTest {
 protected:
  // Selects `theme` from the View menu's command, so the switch runs in timed UI tasks, and pumps
  // until the window draws it and the deferred tasks ran.
  void Switch(ThemeChoice theme, bool dark) {
    const CommandId id = theme == ThemeChoice::kDark    ? CommandId::kThemeDark
                         : theme == ThemeChoice::kLight ? CommandId::kThemeLight
                                                        : CommandId::kThemeSystem;
    Command(static_cast<int>(id));
    ASSERT_TRUE(Pump([this, dark] { return DarkTitle(app().window().hwnd()) == dark; }));
    PumpFor(kSettle);
  }
};

TEST_F(ThemeTest, DarkChosenAtStartApplies) {
  Start(settings::ThemeSetting::kDark);
  ASSERT_TRUE(Pump([this] { return DarkTitle(app().window().hwnd()); }));
  EXPECT_NE(GetMenuState(GetMenu(app().window().hwnd()), static_cast<UINT>(CommandId::kThemeDark),
                         MF_BYCOMMAND) &
                MF_CHECKED,
            0U);
  EXPECT_LT(TabLuminance(app().window()), 0.3);
  EXPECT_LT(BarLuminance(app().window().hwnd()), 0.3);
}

TEST_F(ThemeTest, TheMenuBarAndTabStripFollowEverySwitch) {
  Start(settings::ThemeSetting::kLight);
  EXPECT_FALSE(DarkTitle(app().window().hwnd()));
  EXPECT_GT(TabLuminance(app().window()), 0.6);
  for (int round = 0; round < 2; ++round) {
    Switch(ThemeChoice::kDark, true);
    EXPECT_LT(TabLuminance(app().window()), 0.3);
    EXPECT_LT(BarLuminance(app().window().hwnd()), 0.3);
    Switch(ThemeChoice::kLight, false);
    EXPECT_GT(TabLuminance(app().window()), 0.6);
    EXPECT_GT(BarLuminance(app().window().hwnd()), 0.6);
  }
}

TEST_F(ThemeTest, ASwitchWithAModalOpenRestylesTheOwnerAfterItCloses) {
  Start(settings::ThemeSetting::kLight);
  Command(static_cast<int>(CommandId::kShowLog));
  Command(static_cast<int>(CommandId::kAbout));
  ASSERT_TRUE(Pump([this] { return app().window().about() != nullptr; }));
  Switch(ThemeChoice::kDark, true);
  EXPECT_TRUE(DarkTitle(app().window().about()->hwnd()));
  ASSERT_NE(app().window().log_window(), nullptr);
  EXPECT_TRUE(DarkTitle(app().window().log_window()->hwnd()));
  static_cast<void>(PostMessageW(app().window().about()->hwnd(), WM_CLOSE, 0, 0));
  ASSERT_TRUE(Pump([this] { return app().window().about() == nullptr; }));
  EXPECT_NE(IsWindowEnabled(app().window().hwnd()), FALSE);
  EXPECT_LT(TabLuminance(app().window()), 0.3) << "the disabled owner was restyled";
}

// Under Dark, the facts box and Show Log's edit draw their border in the theme's line color.
TEST_F(ThemeTest, TheEditBordersTakeTheLineColorUnderDark) {
  Start(settings::ThemeSetting::kDark);
  Command(static_cast<int>(CommandId::kShowLog));
  Command(static_cast<int>(CommandId::kAbout));
  ASSERT_TRUE(Pump([this] {
    return app().window().about() != nullptr && app().window().log_window() != nullptr;
  }));
  const COLORREF line = app().theme().palette().line;
  for (const HWND dialog : {app().window().about()->hwnd(), app().window().log_window()->hwnd()}) {
    const HWND edit = FindWindowExW(dialog, nullptr, L"Edit", nullptr);
    ASSERT_NE(edit, nullptr);
    EXPECT_NE(GetWindowLongPtrW(edit, GWL_EXSTYLE) & WS_EX_CLIENTEDGE, 0);
    EXPECT_EQ(LeftBorder(edit), line);
  }
}

TEST_F(ThemeTest, SystemFollowsAnAppModeChange) {
  Start(settings::ThemeSetting::kSystem);
  Settle();
  // The start's app-mode read is continuous work: wait for it too.
  ASSERT_TRUE(Pump([this] { return app().shell().state().background_count == 0; }));
  const bool before = DarkTitle(app().window().hwnd());
  EXPECT_EQ(before, app().shell().state().dark);
  // Windows sends this after an app-mode change; the controller reads the mode again.
  const wchar_t* area = L"ImmersiveColorSet";
  static_cast<void>(
      SendMessageW(app().window().hwnd(), WM_SETTINGCHANGE, 0, std::bit_cast<LPARAM>(area)));
  EXPECT_EQ(app().shell().state().background_count, 1U);
  ASSERT_TRUE(Pump([this] { return app().shell().state().background_count == 0; }));
  EXPECT_EQ(DarkTitle(app().window().hwnd()), before) << "the mode did not change";
}

TEST_F(ThemeTest, FiftySwitchesLeaveGdiAndUserCountsFlat) {
  Start(settings::ThemeSetting::kLight);
  Command(static_cast<int>(CommandId::kShowLog));
  ASSERT_TRUE(Pump([this] { return app().window().log_window() != nullptr; }));
  // A warm-up switch each way before the guard.
  Switch(ThemeChoice::kDark, true);
  Switch(ThemeChoice::kLight, false);
  // Both counts are taken quiesced (no launch hold, busy operation or pending paint) and settled.
  Quiesce();
  const GdiSettle before = SettleGdi();
  const std::size_t icons = app().window().icons()->handles();
  const test_support::GdiUserCountGuard guard;
  const Stall::Clock::time_point guard_at = Stall::Clock::now();
  // Each switch after which a count moved, printed on a failure.
  std::wstring moves =
      std::format(L"{} | guard at {} us; ", SettleText(before), Microseconds(guard_at));
  std::pair<std::int64_t, std::int64_t> last{0, 0};
  for (int i = 0; i < kSwitches; ++i) {
    const bool dark = i % 2 == 0;
    Switch(dark ? ThemeChoice::kDark : ThemeChoice::kLight, dark);
    const std::pair<std::int64_t, std::int64_t> now{guard.GdiDelta().value_or(0),
                                                    guard.UserDelta().value_or(0)};
    if (now != last) {
      moves.append(
          std::format(L"switch {}: {}, busy {}; ", i + 1, CountState(guard), app().busy().busy()));
      last = now;
    }
  }
  Quiesce();
  moves.append(L"quiesced: ").append(CountState(guard));
  const GdiSettle after = SettleGdi();
  moves.append(L" | ").append(SettleText(after)).append(L": ").append(CountState(guard));
  RecordGdiReading(guard, guard_at);
  EXPECT_EQ(guard.GdiDelta(), 0) << "moves: " << moves;
  EXPECT_EQ(guard.UserDelta(), 0) << "moves: " << moves;
  EXPECT_EQ(app().window().icons()->handles(), icons) << "a switch back creates no icon handle";
}

}  // namespace
}  // namespace qi::ui::test
