// What a new DPI leaves to paint in the main window.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <bit>

#include "gui_fixture.h"
#include "qi/ui/main_window.h"
#include "qi/ui/window.h"

namespace qi::ui::test {
namespace {

using MainWindowLayoutTest = GuiTest;

// WM_DPICHANGED to 1.5 times the DPI in the same frame, as in a maximized window: the page's bottom
// moves up, and the strip it leaves above the status row is painted again.
TEST_F(MainWindowLayoutTest, ADpiChangePaintsWhatThePageUncovers) {
  Start();
  Quiesce();
  const HWND window = app().window().hwnd();
  const auto rect = [window](HWND child) {
    RECT place{};
    EXPECT_NE(GetWindowRect(child, &place), FALSE);
    POINT origin{};
    EXPECT_NE(ClientToScreen(window, &origin), FALSE);
    static_cast<void>(OffsetRect(&place, -origin.x, -origin.y));
    return place;
  };
  const RECT before = rect(page().hwnd());
  ASSERT_EQ(GetUpdateRect(window, nullptr, FALSE), FALSE);
  RECT frame{};
  ASSERT_NE(GetWindowRect(window, &frame), FALSE);
  const auto dpi = static_cast<int>(GetDpiForWindow(window) * 3 / 2);
  static_cast<void>(SendMessageW(window, WM_DPICHANGED, static_cast<WPARAM>(MakeLParam(dpi, dpi)),
                                 std::bit_cast<LPARAM>(&frame)));
  const RECT after = rect(page().hwnd());
  const RECT status = rect(app().window().notice());
  ASSERT_LT(after.bottom, before.bottom);
  ASSERT_LT(after.bottom, status.top);
  const wil::unique_hrgn update(CreateRectRgn(0, 0, 0, 0));
  ASSERT_TRUE(update);
  ASSERT_NE(GetUpdateRgn(window, update.get(), FALSE), ERROR);
  EXPECT_NE(PtInRegion(update.get(), (after.left + after.right) / 2, after.bottom), FALSE)
      << "the first line under the page";
}

}  // namespace
}  // namespace qi::ui::test
