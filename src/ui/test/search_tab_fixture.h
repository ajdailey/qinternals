// The Handles and Modules tab tests' fixture: ProcessesTabTest with a control's notices, a context
// menu held open past the UI task limit, and the clipboard.

#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <numeric>
#include <optional>
#include <ranges>
#include <string>
#include <vector>

#include "processes_tab_fixture.h"
#include "qi/common/process_key.h"
#include "qi/ui/main_window.h"
#include "qi/ui/search_page.h"
#include "qi/ui/window.h"

namespace qi::ui::test {

inline constexpr std::chrono::milliseconds kSearchBound{60000};
inline constexpr std::chrono::milliseconds kSystemBound{180000};
inline constexpr int kTabSwitches = 50;
inline constexpr int kOrderedRows = 300;                    // Several pages.
inline constexpr std::chrono::milliseconds kMenuHold{150};  // Past the UI task limit.
inline constexpr ProcessKey kMockOnly{.pid = 1200, .create_time = 600};

// This process as the process list keys it.
[[nodiscard]] inline ProcessKey OwnKey() {
  FILETIME created{};
  FILETIME exited{};
  FILETIME kernel{};
  FILETIME user{};
  static_cast<void>(GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user));
  constexpr unsigned kHighShift = 32;
  return ProcessKey{
      .pid = GetCurrentProcessId(),
      .create_time = (static_cast<std::uint64_t>(created.dwHighDateTime) << kHighShift) |
                     created.dwLowDateTime};
}

class SearchTabTest : public ProcessesTabTest {
 protected:
  // A right click on display row `row` of `list`, scrolled into view, or the menu key without one
  // (the selected row's menu), as the list reports it to its parent. The menu stays open for
  // kMenuHold, then takes `keys`, or closes without a choice when there are none. Fails when no
  // menu opened.
  void ContextMenu(HWND list, std::optional<int> row, const std::vector<WPARAM>& keys) {
    POINT at{.x = -1, .y = -1};
    if (row) {
      // A click outside the list's window hits no row.
      static_cast<void>(ListView_EnsureVisible(list, *row, FALSE));
      RECT item{.left = LVIR_LABEL, .top = 0, .right = 0, .bottom = 0};
      ASSERT_NE(SendMessageW(list, LVM_GETITEMRECT, static_cast<WPARAM>(*row),
                             std::bit_cast<LPARAM>(&item)),
                FALSE);
      at = POINT{.x = (item.left + item.right) / 2, .y = (item.top + item.bottom) / 2};
      static_cast<void>(ClientToScreen(list, &at));
    }
    // Shared: the task's copy must not throw, and the task can outlive a menu that never opened.
    struct Pending {
      std::vector<WPARAM> keys;
      bool waiting = true;
      bool opened = false;
    };
    const auto pending = std::make_shared<Pending>(keys);
    static_cast<void>(dispatcher().After(kMenuHold, L"test menu keys", [this, pending] {
      if (!pending->waiting) {
        return;
      }
      const HWND menu = FindWindowW(L"#32768", nullptr);
      pending->opened = menu != nullptr;
      menu_disabled_ = DisabledItems(menu);
      if (menu == nullptr || pending->keys.empty()) {
        static_cast<void>(EndMenu());
        return;
      }
      for (const WPARAM key : pending->keys) {
        static_cast<void>(PostMessageW(menu, WM_KEYDOWN, key, 0));
      }
    }));
    static_cast<void>(SendMessageW(GetParent(list), WM_CONTEXTMENU, std::bit_cast<WPARAM>(list),
                                   MakeLParam(at.x, at.y)));
    pending->waiting = false;
    ASSERT_TRUE(pending->opened) << "no context menu opened for row " << row.value_or(-1);
  }
  // Whether each item of the last menu ContextMenu opened was disabled.
  [[nodiscard]] const std::vector<bool>& menu_disabled() const noexcept { return menu_disabled_; }
  // A virtual list sorted the other way round than its result keeps the rows on top and selected
  // across a replacement. `show` shows kOrderedRows rows numbered from its argument, the last one
  // first, and `text` is a display row's number.
  static void ExpectPlaceKept(HWND list, const std::function<void(int)>& show,
                              const std::function<std::wstring(int)>& text) {
    constexpr int kNewRows = 5;
    constexpr int kSelectedBelow = 2;
    constexpr UINT kState = LVIS_SELECTED | LVIS_FOCUSED;
    ASSERT_LT(ListView_GetCountPerPage(list), kOrderedRows / 2);
    for (const int top : {0, kOrderedRows / 2}) {
      show(0);
      RECT item{.left = LVIR_BOUNDS, .top = 0, .right = 0, .bottom = 0};
      ASSERT_NE(SendMessageW(list, LVM_GETITEMRECT, 0, std::bit_cast<LPARAM>(&item)), FALSE);
      static_cast<void>(
          ListView_Scroll(list, 0, (top - ListView_GetTopIndex(list)) * (item.bottom - item.top)));
      ASSERT_EQ(ListView_GetTopIndex(list), top);
      ListView_SetItemState(list, top + kSelectedBelow, kState, kState);
      const std::wstring on_top = text(top);
      const std::wstring selected = text(top + kSelectedBelow);
      show(kNewRows);
      EXPECT_EQ(text(ListView_GetTopIndex(list)), on_top) << "from row " << top;
      EXPECT_EQ(text(ListView_GetNextItem(list, -1, LVNI_SELECTED)), selected);
      EXPECT_EQ(ListView_GetTopIndex(list), top + kNewRows) << "the new rows sort first";
    }
  }
  // The display order of ExpectPlaceKept's rows.
  [[nodiscard]] static std::vector<std::uint32_t> LastFirst() {
    std::vector<std::uint32_t> order(kOrderedRows);
    std::ranges::iota(std::views::reverse(order), 0U);
    return order;
  }
  // Gives the window its least size, and expects each control of `page` whole and over no other,
  // `filters` being its own ones, and the list to show its header and kLeastRows rows.
  void ExpectLeastSizeFits(const SearchPage& page, const std::vector<HWND>& filters) {
    constexpr int kLeastRows = 3;
    static_cast<void>(SetWindowPos(app().window().hwnd(), nullptr, 0, 0, 1, 1,
                                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    RECT client{};
    ASSERT_NE(GetClientRect(page.hwnd(), &client), FALSE);
    POINT origin{};
    ASSERT_NE(ClientToScreen(page.hwnd(), &origin), FALSE);
    std::vector<HWND> controls{page.find(),         page.regex(),         page.search(),
                               page.cancel(),       page.refresh(),       page.taken(),
                               page.auto_refresh(), page.pattern_error(), page.count(),
                               page.list(),         page.status()};
    controls.insert(controls.end(), filters.begin(), filters.end());
    std::vector<RECT> placed;
    placed.reserve(controls.size());
    for (const HWND control : controls) {
      RECT rect{};
      ASSERT_NE(GetWindowRect(control, &rect), FALSE);
      static_cast<void>(OffsetRect(&rect, -origin.x, -origin.y));
      EXPECT_GT(rect.right, rect.left) << "control " << placed.size();
      EXPECT_GE(rect.left, 0) << "control " << placed.size();
      EXPECT_LE(rect.right, client.right) << "control " << placed.size();
      EXPECT_LE(rect.bottom, client.bottom) << "control " << placed.size();
      for (const RECT& other : placed) {
        RECT both{};
        EXPECT_EQ(IntersectRect(&both, &rect, &other), FALSE) << "control " << placed.size();
      }
      placed.push_back(rect);
    }
    const int rows = ListView_GetCountPerPage(page.list());
    RecordProperty("least_size_rows", rows);
    EXPECT_GE(rows, kLeastRows);
  }
  // The clipboard's text; empty when it holds none.
  [[nodiscard]] static std::wstring ClipboardText() {
    std::wstring text;
    if (OpenClipboard(nullptr) != FALSE) {
      if (const HANDLE data = GetClipboardData(CF_UNICODETEXT); data != nullptr) {
        if (const auto* chars = static_cast<const wchar_t*>(GlobalLock(data)); chars != nullptr) {
          text = chars;
          static_cast<void>(GlobalUnlock(data));
        }
      }
      static_cast<void>(CloseClipboard());
    }
    return text;
  }
  // A control's notice `code` as its parent receives it.
  static void Notify(HWND control, unsigned code) {
    constexpr unsigned kHighWordShift = 16;
    const auto command = static_cast<WPARAM>(static_cast<unsigned>(GetDlgCtrlID(control)) |
                                             (code << kHighWordShift));
    static_cast<void>(
        SendMessageW(GetParent(control), WM_COMMAND, command, std::bit_cast<LPARAM>(control)));
  }
  // A button's click as its parent receives it.
  static void Click(HWND button) { Notify(button, BN_CLICKED); }
  // Item `index` chosen in a drop-down list.
  static void Choose(HWND combo, int index) {
    static_cast<void>(SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(index), 0));
    Notify(combo, CBN_SELCHANGE);
  }
  // Selects the Processes tab's row of `name`.
  void SelectProcess(const std::wstring& name) {
    const int row = RowOf(name);
    ASSERT_GE(row, 0) << name;
    ListView_SetItemState(list(), row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
  }

 private:
  // Whether each item of the popup menu in window `menu` is grayed.
  [[nodiscard]] static std::vector<bool> DisabledItems(HWND menu) {
    const auto items = std::bit_cast<HMENU>(SendMessageW(menu, MN_GETHMENU, 0, 0));
    std::vector<bool> disabled(static_cast<std::size_t>(std::max(0, GetMenuItemCount(items))));
    for (std::size_t i = 0; i < disabled.size(); ++i) {
      disabled.at(i) = (GetMenuState(items, static_cast<UINT>(i), MF_BYPOSITION) & MF_GRAYED) != 0;
    }
    return disabled;
  }

  std::vector<bool> menu_disabled_;
};

}  // namespace qi::ui::test
