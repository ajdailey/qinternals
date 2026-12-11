// ListColumns on a list view of its own: the messages each change of the layout sends, and the
// columns, widths and order after it; RedrawPause on a shown and a hidden window.

#include "qi/ui/list_columns.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <array>
#include <bit>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/redraw_pause.h"
#include "qi/ui/strings.h"

namespace qi::ui::test {
namespace {

using snapshot::ColumnLayout;
using snapshot::ProcessColumn;
using snapshot::ShownColumn;

constexpr UINT kDpi = USER_DEFAULT_SCREEN_DPI;
constexpr std::size_t kTextLength = 64;
constexpr SIZE kListSize{.cx = 400, .cy = 200};

// The column messages sent to any list on this thread.
struct Sent {
  int inserts = 0;
  int deletes = 0;
  int widths = 0;
  int orders = 0;
  // Of any window: painted, erased, or its frame drawn. Each is in TheTrace.
  int paints = 0;        // From the first width on, until a list draws again.
  int other_paints = 0;  // Before and after that.

  friend bool operator==(const Sent&, const Sent&) = default;
};
[[nodiscard]] Sent& TheSent() {
  static Sent sent;
  return sent;
}
// What one Apply sent, in order: each width change and redraw switch as a step, and each paint
// message with the window's class, its state and the step it came in.
[[nodiscard]] std::wstring& TheTrace() {
  static std::wstring trace;
  return trace;
}
// Whether a list's widths are changing: from the first LVM_SETCOLUMNWIDTH to its WM_SETREDRAW TRUE.
[[nodiscard]] bool& TheWidthsChange() {
  static bool change = false;
  return change;
}
void Trace(const CWPSTRUCT& sent) {
  std::array<wchar_t, kTextLength> name{};
  static_cast<void>(GetClassNameW(sent.hwnd, name.data(), static_cast<int>(name.size())));
  const auto add = [&name](const std::wstring& what) {
    TheTrace().append(std::format(L"[{}: {}] ", name.data(), what));
  };
  const auto paint = [&add, &sent](const wchar_t* message) {
    add(std::format(L"{}, {}", message,
                    IsWindowVisible(sent.hwnd) != FALSE ? L"visible" : L"not visible"));
  };
  switch (sent.message) {
    case LVM_SETCOLUMNWIDTH:
      add(std::format(L"width of column {}", sent.wParam));
      TheWidthsChange() = true;
      break;
    case WM_SETREDRAW:
      add(sent.wParam != FALSE ? L"redraw on" : L"redraw off");
      if (sent.wParam != FALSE && std::wstring_view(name.data()) == WC_LISTVIEWW) {
        TheWidthsChange() = false;
      }
      break;
    case WM_PAINT:
      paint(L"WM_PAINT");
      break;
    case WM_ERASEBKGND:
      paint(L"WM_ERASEBKGND");
      break;
    case WM_NCPAINT:
      paint(L"WM_NCPAINT");
      break;
    default:
      break;
  }
}
// No CALLBACK: x64 and ARM64 have one calling convention, and Semgrep's C++ parser stops at
// CALLBACK here.
LRESULT CountColumnMessages(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HC_ACTION) {
    const auto& sent = *std::bit_cast<const CWPSTRUCT*>(lparam);
    Trace(sent);
    switch (sent.message) {
      case LVM_INSERTCOLUMNW:
        ++TheSent().inserts;
        break;
      case LVM_DELETECOLUMN:
        ++TheSent().deletes;
        break;
      case LVM_SETCOLUMNWIDTH:
        ++TheSent().widths;
        break;
      case LVM_SETCOLUMNORDERARRAY:
        ++TheSent().orders;
        break;
      case WM_PAINT:
      case WM_ERASEBKGND:
      case WM_NCPAINT:
        ++(TheWidthsChange() ? TheSent().paints : TheSent().other_paints);
        break;
      default:
        break;
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

class ListColumnsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const INITCOMMONCONTROLSEX classes{.dwSize = sizeof(INITCOMMONCONTROLSEX),
                                       .dwICC = ICC_LISTVIEW_CLASSES};
    ASSERT_NE(InitCommonControlsEx(&classes), FALSE);
    // A child, as on the Processes page.
    parent_.reset(CreateWindowExW(0, L"STATIC", L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, kListSize.cx,
                                  kListSize.cy, nullptr, nullptr, GetModuleHandleW(nullptr),
                                  nullptr));
    ASSERT_TRUE(parent_);
    list_.reset(CreateWindowExW(
        0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_OWNERDATA, 0, 0,
        kListSize.cx, kListSize.cy, parent_.get(), nullptr, GetModuleHandleW(nullptr), nullptr));
    ASSERT_TRUE(list_);
    hook_.reset(
        SetWindowsHookExW(WH_CALLWNDPROC, &CountColumnMessages, nullptr, GetCurrentThreadId()));
    ASSERT_TRUE(hook_);
  }

  // Shows the list with rows and lets it paint.
  void Show() {
    constexpr int kRows = 10;
    ListView_SetItemCount(list_.get(), kRows);
    static_cast<void>(ShowWindow(parent_.get(), SW_SHOWNOACTIVATE));
    static_cast<void>(
        RedrawWindow(parent_.get(), nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN));
  }
  [[nodiscard]] bool NeedsPaint() const {
    return GetUpdateRect(list_.get(), nullptr, FALSE) != FALSE;
  }

  // The messages one Apply sends.
  [[nodiscard]] Sent Apply(const std::vector<ShownColumn>& columns, UINT dpi = kDpi) {
    TheSent() = {};
    TheTrace().clear();
    TheWidthsChange() = false;
    columns_.Apply(list_.get(), ColumnLayout(columns), dpi);
    return TheSent();
  }
  // The header's titles in display order, each with its width.
  [[nodiscard]] std::vector<std::wstring> Header() const {
    std::vector<int> order(static_cast<std::size_t>(columns_.count()));
    static_cast<void>(ListView_GetColumnOrderArray(list_.get(), columns_.count(), order.data()));
    std::vector<std::wstring> titles;
    for (const int subitem : order) {
      std::array<wchar_t, kTextLength> text{};
      LVCOLUMNW column{};
      column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
      column.pszText = text.data();
      column.cchTextMax = static_cast<int>(text.size());
      static_cast<void>(ListView_GetColumn(list_.get(), subitem, &column));
      EXPECT_EQ(column.iSubItem, subitem);
      titles.push_back(Shown(text.data(), column.cx));
    }
    return titles;
  }
  [[nodiscard]] static std::wstring Shown(const std::wstring& title, int width) {
    return title + L" " + std::to_wstring(width);
  }
  [[nodiscard]] static std::wstring Shown(ProcessColumn column, int width) {
    return Shown(Text(ListColumnOf(column).title), width);
  }
  [[nodiscard]] const ListColumns& columns() const { return columns_; }
  [[nodiscard]] HWND parent() const { return parent_.get(); }
  // The header shows, with the first row right under it.
  void ExpectHeader() const {
    const HWND header = ListView_GetHeader(list_.get());
    EXPECT_NE(IsWindowVisible(header), FALSE);
    RECT titles{};
    RECT row{};
    EXPECT_NE(GetClientRect(header, &titles), FALSE);
    EXPECT_NE(ListView_GetItemRect(list_.get(), 0, &row, LVIR_BOUNDS), FALSE);
    EXPECT_GT(titles.bottom, 0);
    EXPECT_EQ(row.top, titles.bottom);
  }

 private:
  wil::unique_hwnd parent_;
  wil::unique_hwnd list_;
  wil::unique_hhook hook_;
  ListColumns columns_;
};

TEST_F(ListColumnsTest, OnlyWhatDiffersIsSent) {
  const ShownColumn name{.column = ProcessColumn::kName, .width = 200};
  const ShownColumn pid{.column = ProcessColumn::kPid, .width = 60};
  const ShownColumn cpu{.column = ProcessColumn::kCpu, .width = 50};
  const ShownColumn user{.column = ProcessColumn::kUser, .width = 150};
  EXPECT_EQ(Apply({name, pid, cpu}), (Sent{.inserts = 3})) << "each inserted with its width";
  EXPECT_EQ(Apply({name, pid, cpu}), Sent{});

  // A column from the middle goes, one joins: the rest stay.
  EXPECT_EQ(Apply({name, cpu, user}), (Sent{.inserts = 1, .deletes = 1}));
  EXPECT_EQ(Header(), (std::vector<std::wstring>{Shown(ProcessColumn::kName, 200),
                                                 Shown(ProcessColumn::kCpu, 50),
                                                 Shown(ProcessColumn::kUser, 150)}));
  EXPECT_EQ(columns().At(1), ProcessColumn::kCpu);
  EXPECT_EQ(columns().IndexOf(ProcessColumn::kPid), -1);

  const ShownColumn wide{.column = ProcessColumn::kCpu, .width = 70};
  EXPECT_EQ(Apply({name, wide, user}), (Sent{.widths = 1}));
  EXPECT_EQ(Apply({user, name, wide}), (Sent{.orders = 1}));
  EXPECT_EQ(Header(), (std::vector<std::wstring>{Shown(ProcessColumn::kUser, 150),
                                                 Shown(ProcessColumn::kName, 200),
                                                 Shown(ProcessColumn::kCpu, 70)}));
  EXPECT_EQ(Apply({user, name, wide}, 2 * kDpi), (Sent{.widths = 3}));
}

// Every width of a shown list changes: no window draws until the list's redraw is on again, which
// erases it at once.
TEST_F(ListColumnsTest, AShownListPaintsOnceAfterItsWidthsChange) {
  const std::vector<ShownColumn> shown{{.column = ProcessColumn::kName, .width = 200},
                                       {.column = ProcessColumn::kPid, .width = 60},
                                       {.column = ProcessColumn::kCpu, .width = 50}};
  static_cast<void>(Apply(shown));
  Show();
  ASSERT_FALSE(NeedsPaint());
  ExpectHeader();
  const Sent sent = Apply(shown, 2 * kDpi);
  EXPECT_EQ(sent.widths, 3);
  EXPECT_EQ(sent.paints, 0) << TheTrace();
  EXPECT_TRUE(NeedsPaint() || sent.other_paints > 0) << TheTrace();
  ExpectHeader();
}

// The page is paused around a DPI change: neither the list nor its header paints in it.
TEST_F(ListColumnsTest, AListUnderAPausedParentPaintsNothing) {
  const std::vector<ShownColumn> shown{{.column = ProcessColumn::kName, .width = 200},
                                       {.column = ProcessColumn::kPid, .width = 60}};
  static_cast<void>(Apply(shown));
  Show();
  {
    const RedrawPause pause(parent());
    EXPECT_EQ(Apply(shown, 2 * kDpi), (Sent{.widths = 2})) << TheTrace();
  }
  EXPECT_TRUE(NeedsPaint());
  ExpectHeader();
}

// The Process column is subitem 0 of a new list wherever the layout shows it.
TEST_F(ListColumnsTest, TheProcessColumnIsTheFirstSubitem) {
  EXPECT_EQ(Apply({{.column = ProcessColumn::kPid, .width = 60},
                   {.column = ProcessColumn::kName, .width = 200}}),
            (Sent{.inserts = 2, .orders = 1}));
  EXPECT_EQ(columns().At(0), ProcessColumn::kName);
  EXPECT_EQ(Header(), (std::vector<std::wstring>{Shown(ProcessColumn::kPid, 60),
                                                 Shown(ProcessColumn::kName, 200)}));
}

TEST(RedrawPauseTest, AShownWindowDrawsAgainAndAHiddenOneStaysHidden) {
  const wil::unique_hwnd parent(CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 100, 100,
                                                nullptr, nullptr, GetModuleHandleW(nullptr),
                                                nullptr));
  ASSERT_TRUE(parent);
  for (const DWORD shown : {DWORD{WS_VISIBLE}, DWORD{0}}) {
    const wil::unique_hwnd child(CreateWindowExW(0, L"STATIC", L"", WS_CHILD | shown, 0, 0, 50, 50,
                                                 parent.get(), nullptr, GetModuleHandleW(nullptr),
                                                 nullptr));
    ASSERT_TRUE(child);
    const auto visible = [&child] {
      return static_cast<DWORD>(GetWindowLongPtrW(child.get(), GWL_STYLE)) & WS_VISIBLE;
    };
    {
      const RedrawPause pause(child.get());
      EXPECT_EQ(visible(), 0U);
      const RedrawPause inner(child.get());
    }
    EXPECT_EQ(visible(), shown);
  }
}

}  // namespace
}  // namespace qi::ui::test
