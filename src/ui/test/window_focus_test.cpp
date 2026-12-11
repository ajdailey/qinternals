// Where the main window's focus is when it is activated and when a tab is selected. DefWindowProcW
// gives an activated window the focus itself, where the arrow keys reach no row. The dialogs'
// focus: HighlightDialogTest.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>

#include "gui_fixture.h"
#include "mock_processes.h"
#include "processes_tab_fixture.h"
#include "qi/ui/main_window.h"

namespace qi::ui::test {
namespace {

class WindowFocusTest : public ProcessesTabTest {
 protected:
  [[nodiscard]] HWND window() { return app().window().hwnd(); }
  void SelectTab(CommandId tab) { SendCommand(static_cast<int>(tab)); }
  // Another program's window is active for a moment.
  void ActivateAgain() {
    static_cast<void>(SendMessageW(window(), WM_ACTIVATE, WA_INACTIVE, 0));
    static_cast<void>(SetFocus(nullptr));
    static_cast<void>(SendMessageW(window(), WM_ACTIVATE, WA_ACTIVE, 0));
  }
};

TEST_F(WindowFocusTest, TheListHasTheFocusFromTheFirstActivation) {
  StartWith(OnePerCategory());
  static_cast<void>(SendMessageW(window(), WM_ACTIVATE, WA_ACTIVE, 0));
  ASSERT_EQ(GetFocus(), list());
  Press(list(), VK_DOWN, false);
  EXPECT_GE(Selected(), 0);
}

TEST_F(WindowFocusTest, TheLastControlHasTheFocusAgainWhenTheWindowIsActivated) {
  StartWith(OnePerCategory());
  for (const HWND control : {page().filter(), list()}) {
    static_cast<void>(SetFocus(control));
    ASSERT_EQ(GetFocus(), control);
    ActivateAgain();
    EXPECT_EQ(GetFocus(), control);
  }
}

// On another tab the window has the focus, also after an activation; the list has it again with its
// page.
TEST_F(WindowFocusTest, AListOnAHiddenTabHasNoFocus) {
  StartWith(OnePerCategory());
  static_cast<void>(SetFocus(list()));
  SelectTab(CommandId::kTab2);
  EXPECT_EQ(GetFocus(), window());
  ActivateAgain();
  EXPECT_EQ(GetFocus(), window());
  SelectTab(CommandId::kTab1);
  EXPECT_EQ(GetFocus(), list());
  ActivateAgain();
  EXPECT_EQ(GetFocus(), list());
}

// A tab selected while another window is active: the list is noted, its page hidden.
TEST_F(WindowFocusTest, AnActivationLeavesAHiddenOrDisabledPageWithoutTheFocus) {
  StartWith(OnePerCategory());
  static_cast<void>(SetFocus(list()));
  static_cast<void>(SendMessageW(window(), WM_ACTIVATE, WA_INACTIVE, 0));
  static_cast<void>(SetFocus(nullptr));
  SelectTab(CommandId::kTab2);
  static_cast<void>(SendMessageW(window(), WM_ACTIVATE, WA_ACTIVE, 0));
  EXPECT_EQ(GetFocus(), window());

  SelectTab(CommandId::kTab1);
  ASSERT_EQ(GetFocus(), list());
  static_cast<void>(SendMessageW(window(), WM_ACTIVATE, WA_INACTIVE, 0));
  static_cast<void>(SetFocus(nullptr));
  static_cast<void>(EnableWindow(page().hwnd(), FALSE));
  static_cast<void>(SendMessageW(window(), WM_ACTIVATE, WA_ACTIVE, 0));
  EXPECT_EQ(GetFocus(), window());
  static_cast<void>(EnableWindow(page().hwnd(), TRUE));
  ActivateAgain();
  EXPECT_EQ(GetFocus(), list());
}

}  // namespace
}  // namespace qi::ui::test
