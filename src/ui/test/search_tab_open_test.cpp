// The first selection of the Handles and Modules tabs: each page is laid out once, where the
// Processes page is, without a layout of the main window; and the focus in Find, which follows in
// a task of its own unless the tab changes, a modal disables the window or the window ends first.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <algorithm>
#include <bit>
#include <map>
#include <memory>
#include <vector>

#include "qi/ui/handles_page.h"
#include "qi/ui/main_window.h"
#include "qi/ui/modules_page.h"
#include "qi/ui/search_page.h"
#include "qi/ui/window.h"
#include "search_tab_fixture.h"

namespace qi::ui::test {
namespace {

// The messages a window was sent.
struct Sent {
  int moves = 0;              // WM_WINDOWPOSCHANGING.
  int sizes = 0;              // WM_WINDOWPOSCHANGED with a new size.
  std::vector<WPARAM> fonts;  // WM_SETFONT's.
};
[[nodiscard]] std::map<HWND, Sent>& TheSent() {
  static std::map<HWND, Sent> sent;
  return sent;
}
// No CALLBACK: x64 and ARM64 have one calling convention, and Semgrep's C++ parser stops at
// CALLBACK here.
LRESULT CountLayoutMessages(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HC_ACTION) {
    const auto& message = *std::bit_cast<const CWPSTRUCT*>(lparam);
    if (message.message == WM_WINDOWPOSCHANGING) {
      ++TheSent()[message.hwnd].moves;
    } else if (message.message == WM_WINDOWPOSCHANGED &&
               (std::bit_cast<const WINDOWPOS*>(message.lParam)->flags & SWP_NOSIZE) == 0) {
      ++TheSent()[message.hwnd].sizes;
    } else if (message.message == WM_SETFONT) {
      TheSent()[message.hwnd].fonts.push_back(message.wParam);
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

class SearchTabOpenTest : public SearchTabTest {
 protected:
  [[nodiscard]] HandlesPage& handles() { return app().window().handles_page(); }
  [[nodiscard]] ModulesPage& modules() { return app().window().modules_page(); }
  // Selects a search tab for the first time through `command`, counting the messages sent.
  void Select(CommandId command) {
    TheSent().clear();
    const wil::unique_hhook hook(
        SetWindowsHookExW(WH_CALLWNDPROC, &CountLayoutMessages, nullptr, GetCurrentThreadId()));
    ASSERT_TRUE(hook);
    SendCommand(static_cast<int>(command));
  }
  // After Select: `made` was laid out once, in the Processes page's place, and nothing else was.
  void ExpectOneLayout(const SearchPage& made) {
    ASSERT_NE(made.list(), nullptr);
    EXPECT_EQ(TheSent()[made.hwnd()].sizes, 1);
    for (const HWND control : {made.find(), made.search(), made.count(), made.list()}) {
      EXPECT_EQ(TheSent()[control].sizes, 1);
    }
    EXPECT_EQ(TheSent()[app().window().tabs()].moves, 0) << "a layout of the main window";
    EXPECT_EQ(TheSent()[app().window().notice()].moves, 0) << "a layout of the main window";
    RECT processes{};
    RECT placed{};
    ASSERT_NE(GetWindowRect(page().hwnd(), &processes), FALSE);
    ASSERT_NE(GetWindowRect(made.hwnd(), &placed), FALSE);
    EXPECT_NE(EqualRect(&placed, &processes), FALSE);
    EXPECT_EQ(GetWindow(made.hwnd(), GW_HWNDPREV), page().hwnd()) << "the Tab order";
  }
  // After Select: the page's controls and the list's header got the window's font, once.
  void ExpectWindowFont(const SearchPage& made) {
    const LRESULT font = SendMessageW(app().window().tabs(), WM_GETFONT, 0, 0);
    ASSERT_NE(font, 0);
    for (const HWND control : {made.find(), made.auto_refresh(), made.count(), made.list(),
                               ListView_GetHeader(made.list())}) {
      EXPECT_EQ(SendMessageW(control, WM_GETFONT, 0, 0), font);
      EXPECT_EQ(std::ranges::count(TheSent()[control].fonts, std::bit_cast<WPARAM>(font)), 1);
    }
  }
  // Pumps until every task deferred so far has run.
  void RunDeferred() {
    const auto ran = std::make_shared<bool>(false);
    dispatcher().Defer(L"test deferred", [ran] { *ran = true; });
    ASSERT_TRUE(Pump([&ran] { return *ran; }));
  }
};

TEST_F(SearchTabOpenTest, TheHandlesPageIsLaidOutOnce) {
  Start();
  ASSERT_NO_FATAL_FAILURE(Select(CommandId::kTab3));
  ExpectOneLayout(handles());
  ExpectWindowFont(handles());
  Settle();
}

TEST_F(SearchTabOpenTest, TheModulesPageIsLaidOutOnce) {
  Start();
  ASSERT_NO_FATAL_FAILURE(Select(CommandId::kTab4));
  ExpectOneLayout(modules());
  ExpectWindowFont(modules());
  Settle();
}

TEST_F(SearchTabOpenTest, TheFocusInFindFollowsTheCommandInATaskOfItsOwn) {
  Start();
  SendCommand(static_cast<int>(CommandId::kFindHandle));
  ASSERT_NE(handles().find(), nullptr);
  EXPECT_NE(GetFocus(), handles().find()) << "in the command's task";
  ASSERT_NO_FATAL_FAILURE(RunDeferred());
  EXPECT_EQ(GetFocus(), handles().find());

  // A pattern, so the search finds few rows.
  static_cast<void>(SetWindowTextW(handles().find(), L"\\ntdll.dll"));
  Click(handles().in_modules());
  ASSERT_NE(modules().find(), nullptr);
  EXPECT_NE(GetFocus(), modules().find()) << "in the button's task";
  ASSERT_NO_FATAL_FAILURE(RunDeferred());
  EXPECT_EQ(GetFocus(), modules().find());
  Settle();
}

// The switch drops it for good: also when the tab is selected again before the task runs.
TEST_F(SearchTabOpenTest, ATabSwitchDropsTheFocusInFind) {
  Start();
  SendCommand(static_cast<int>(CommandId::kFindHandle));
  SendCommand(static_cast<int>(CommandId::kTab1));
  ASSERT_NO_FATAL_FAILURE(RunDeferred());
  EXPECT_NE(GetFocus(), handles().find());

  SendCommand(static_cast<int>(CommandId::kFindHandle));
  SendCommand(static_cast<int>(CommandId::kTab1));
  SendCommand(static_cast<int>(CommandId::kTab3));
  ASSERT_NO_FATAL_FAILURE(RunDeferred());
  EXPECT_NE(GetFocus(), handles().find());
  Settle();
}

// The window disabled as a modal disables it. Find's selection shows whether the task ran: Windows
// can refuse the focus under a disabled window by itself.
TEST_F(SearchTabOpenTest, ADisabledWindowDropsTheFocusInFind) {
  constexpr int kTextLength = 4;
  Start();
  SendCommand(static_cast<int>(CommandId::kTab3));
  const HWND find = handles().find();
  ASSERT_NE(find, nullptr);
  static_cast<void>(SetWindowTextW(find, L"mock"));
  ASSERT_EQ(SendMessageW(find, EM_GETSEL, 0, 0), 0);
  const HWND window = app().window().hwnd();
  SendCommand(static_cast<int>(CommandId::kFindHandle));
  {
    static_cast<void>(EnableWindow(window, FALSE));
    const auto enable =
        wil::scope_exit([window]() noexcept { static_cast<void>(EnableWindow(window, TRUE)); });
    ASSERT_NO_FATAL_FAILURE(RunDeferred());
    EXPECT_NE(GetFocus(), find);
    EXPECT_EQ(SendMessageW(find, EM_GETSEL, 0, 0), 0) << "the task set the focus in Find";
  }
  SendCommand(static_cast<int>(CommandId::kFindHandle));
  ASSERT_NO_FATAL_FAILURE(RunDeferred());
  EXPECT_EQ(GetFocus(), find);
  EXPECT_EQ(SendMessageW(find, EM_GETSEL, 0, 0), MakeLParam(0, kTextLength));
  Settle();
}

// The shutdown closes the dispatcher before the message returns, so the task never runs.
TEST_F(SearchTabOpenTest, TheEndOfTheWindowDropsTheFocusInFind) {
  Start();
  SendCommand(static_cast<int>(CommandId::kFindHandle));
  const HWND find = handles().find();
  ASSERT_NE(find, nullptr);
  static_cast<void>(SendMessageW(app().window().hwnd(), WM_ENDSESSION, TRUE, 0));
  ASSERT_NE(IsWindow(find), FALSE);
  EXPECT_NE(GetFocus(), find);
  PumpFor(kMenuHold);
  EXPECT_NE(GetFocus(), find);
}

// The dispatcher still runs the task, after the window is destroyed.
TEST_F(SearchTabOpenTest, AClosedWindowDropsTheFocusInFind) {
  Start();
  SendCommand(static_cast<int>(CommandId::kFindHandle));
  static_cast<void>(SendMessageW(app().window().hwnd(), WM_CLOSE, 0, 0));
  PumpFor(kMenuHold);
  EXPECT_TRUE(quit());
  EXPECT_EQ(app().window().hwnd(), nullptr);
}

}  // namespace
}  // namespace qi::ui::test
