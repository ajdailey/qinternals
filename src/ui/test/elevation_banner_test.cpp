// The banner of an unelevated run and File > Restart as Administrator, with a launcher that answers
// as a declined prompt does.

#include "qi/ui/elevation_banner.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "gui_fixture.h"
#include "page_controls.h"
#include "qi/controllers/notice.h"
#include "qi/ui/main_window.h"

namespace qi::ui::test {
namespace {

constexpr std::size_t kClassLength = 64;

// Refuses every button of a banner. No CALLBACK: x64 and ARM64 have one calling convention, and
// Semgrep's C++ parser stops at CALLBACK here.
LRESULT RefuseBannerButtons(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HCBT_CREATEWND) {
    const CREATESTRUCTW& create = *std::bit_cast<const CBT_CREATEWNDW*>(lparam)->lpcs;
    std::array<wchar_t, kClassLength> parent{};
    static_cast<void>(
        GetClassNameW(create.hwndParent, parent.data(), static_cast<int>(parent.size())));
    const auto text_id = std::bit_cast<HMENU>(std::intptr_t{-1});  // The banner's static control.
    if (std::wstring_view(parent.data()) == L"QInternalsBanner" && create.hMenu != text_id) {
      return 1;
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

class ElevationBannerTest : public GuiTest {
 protected:
  [[nodiscard]] UINT RestartState() {
    return GetMenuState(GetMenu(app().window().hwnd()),
                        static_cast<UINT>(CommandId::kRestartAsAdministrator), MF_BYCOMMAND);
  }
  [[nodiscard]] int PageTop() {
    RECT page{};
    static_cast<void>(GetWindowRect(this->page().hwnd(), &page));
    return page.top;
  }
};

TEST_F(ElevationBannerTest, TheBannerShowsUnelevatedAndRestarts) {
  set_elevated(false);
  Start();
  const ElevationBanner& banner = app().window().banner();
  EXPECT_NE(IsWindowVisible(banner.hwnd()), FALSE);
  EXPECT_EQ(RestartState() & MF_DISABLED, 0U);
  RECT frame{};
  static_cast<void>(GetWindowRect(banner.hwnd(), &frame));
  EXPECT_EQ(PageTop(), frame.bottom) << "the page starts under it";

  static_cast<void>(SendMessageW(banner.restart(), BM_CLICK, 0, 0));
  EXPECT_EQ(IsWindowEnabled(banner.restart()), FALSE) << "one at a time";
  ASSERT_TRUE(Pump([this] { return app().shell().state().notice.has_value(); }));
  EXPECT_EQ(app().shell().state().notice.value_or(controllers::Notice{}).kind,
            controllers::NoticeKind::kRestartDeclined);
  EXPECT_NE(IsWindowEnabled(banner.restart()), FALSE) << "to try again";
  EXPECT_FALSE(quit()) << "the window stays";
  const std::vector<std::wstring> elevated = launcher().elevated();
  ASSERT_EQ(elevated.size(), 1U);
  EXPECT_TRUE(elevated.front().starts_with(L"--restart-event ")) << elevated.front();

  const int top = PageTop();
  static_cast<void>(SendMessageW(banner.hide(), BM_CLICK, 0, 0));
  EXPECT_EQ(IsWindowVisible(banner.hwnd()), FALSE);
  EXPECT_LT(PageTop(), top) << "the page takes its place";
  EXPECT_EQ(RestartState() & MF_DISABLED, 0U) << "still under File";
}

TEST_F(ElevationBannerTest, AnElevatedRunWithoutASettingsFolderNamesIt) {
  Start();
  app().shell().Notify(controllers::NoticeKind::kSettingsFolderUnusable, L"C:\\mock local", true);
  Settle();
  EXPECT_EQ(detail::WindowText(app().window().notice()),
            L"QInternals uses the default settings and saves no settings or log file. It runs as "
            L"administrator and could not confirm that this folder is yours: C:\\mock local");
}

TEST_F(ElevationBannerTest, AnElevatedRunHasNeither) {
  Start();
  EXPECT_EQ(app().window().banner().hwnd(), nullptr) << "not made";
  EXPECT_NE(RestartState() & MF_DISABLED, 0U);
}

// A banner whose buttons cannot be made: one WARN, no window left, and the page right under the tab
// strip.
TEST_F(ElevationBannerTest, ABannerThatFailsTakesNoPlace) {
  set_elevated(false);
  const wil::unique_hhook refuse(
      SetWindowsHookExW(WH_CBT, &RefuseBannerButtons, nullptr, GetCurrentThreadId()));
  ASSERT_TRUE(refuse);
  Start();
  EXPECT_EQ(app().window().banner().hwnd(), nullptr);
  EXPECT_EQ(app().window().banner().restart(), nullptr);
  EXPECT_EQ(std::ranges::count_if(
                log().RecentLines(),
                [](const std::wstring& line) { return line.contains(L"the banner was not made"); }),
            1);
  RECT strip{};
  ASSERT_NE(GetWindowRect(app().window().tabs(), &strip), FALSE);
  EXPECT_EQ(PageTop(), strip.bottom);
  EXPECT_EQ(RestartState() & MF_DISABLED, 0U) << "still under File";
}

}  // namespace
}  // namespace qi::ui::test
