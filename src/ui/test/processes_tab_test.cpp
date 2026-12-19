// The Processes tab over the real services and mock processes: the tree and its cells, the header
// and shortcuts, the filter, pause, the selection, a hidden tab and dark pixels.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "gui_fixture.h"
#include "mock_processes.h"
#include "processes_tab_fixture.h"
#include "qi/common/error.h"
#include "qi/common/process_key.h"
#include "qi/controllers/processes_controller.h"
#include "qi/settings/settings.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/gui_resources.h"
#include "qi/ui/main_window.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/processes_page.h"

namespace qi::ui::test {
namespace {

constexpr ProcessKey kEarly{.pid = 700, .create_time = 100};
constexpr ProcessKey kServices{.pid = 800, .create_time = 200};
constexpr ProcessKey kChild{.pid = 900, .create_time = 300};
constexpr ProcessKey kDeep{.pid = 1000, .create_time = 400};
constexpr ProcessKey kDenied{.pid = 1100, .create_time = 500};

// mockservices.exe with a child and a grandchild, and a process no open reaches.
[[nodiscard]] std::vector<MockProcess> FewProcesses() {
  constexpr double kCpu = 12.5;
  constexpr std::uint64_t kKib = 1024;
  std::vector<MockProcess> processes(4);
  processes.at(0).key = kServices;
  processes.at(0).name = L"mockservices.exe";
  processes.at(0).private_bytes = 3 * kKib;
  processes.at(1).key = kChild;
  processes.at(1).name = L"mockchild.exe";
  processes.at(1).parent = kServices.pid;
  processes.at(1).cpu_percent = kCpu;
  processes.at(1).private_bytes = (2 * kKib * kKib) + (kKib * kKib / 2);
  processes.at(1).io_per_second = 2 * kKib;
  processes.at(2).key = kDeep;
  processes.at(2).name = L"mockdeep.exe";
  processes.at(2).parent = kChild.pid;
  processes.at(3).key = kDenied;
  processes.at(3).name = L"mockdenied.exe";
  processes.at(3).denied = true;
  return processes;
}

[[nodiscard]] std::wstring TextOf(HWND window) {
  const int length = GetWindowTextLengthW(window);
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  text.resize(
      static_cast<std::size_t>(std::max(0, GetWindowTextW(window, text.data(), length + 1))));
  return text;
}

// The luminance range, 0 to 1, of `row`'s name cell in `captured`.
struct Range {
  double darkest = 1;
  double brightest = 0;
};
[[nodiscard]] Range NameRange(const CapturedWindow& captured, HWND list, int row) {
  constexpr double kRed = 0.2126;
  constexpr double kGreen = 0.7152;
  constexpr double kBlue = 0.0722;
  constexpr double kChannel = 255.0;
  RECT label{.left = LVIR_LABEL, .top = 0, .right = 0, .bottom = 0};
  static_cast<void>(
      SendMessageW(list, LVM_GETITEMRECT, static_cast<WPARAM>(row), std::bit_cast<LPARAM>(&label)));
  POINT origin{};
  static_cast<void>(ClientToScreen(list, &origin));
  Range range;
  for (int y = label.top + 1; y < label.bottom - 1; ++y) {
    for (int x = label.left + 1; x < label.right - 1; ++x) {
      const COLORREF p = captured.At(POINT{.x = origin.x + x, .y = origin.y + y});
      const double luminance =
          ((kRed * GetRValue(p)) + (kGreen * GetGValue(p)) + (kBlue * GetBValue(p))) / kChannel;
      range.darkest = std::min(range.darkest, luminance);
      range.brightest = std::max(range.brightest, luminance);
    }
  }
  return range;
}

TEST_F(ProcessesTabTest, TheTreeShowsTheMockRows) {
  StartWith(FewProcesses());
  EXPECT_EQ(Names(), (std::vector<std::wstring>{L"System Idle Process", L"System", L"Interrupts",
                                                L"mockservices.exe", L"mockchild.exe",
                                                L"mockdeep.exe", L"mockdenied.exe"}));
  EXPECT_EQ(TextOf(page().count()), L"7 processes");
  const HWND header = ListView_GetHeader(list());
  ASSERT_EQ(Header_GetItemCount(header), static_cast<int>(snapshot::kDefaultColumnCount));

  const int child = RowOf(L"mockchild.exe");
  EXPECT_EQ(Cell(child, ProcessColumn::kPid), L"900");
  EXPECT_EQ(Cell(child, ProcessColumn::kCpu), L"12.5");
  EXPECT_EQ(Cell(child, ProcessColumn::kPrivateBytes), L"2.5 M");
  EXPECT_EQ(Cell(child, ProcessColumn::kWorkingSet), L"5.0 M");
  EXPECT_EQ(Cell(child, ProcessColumn::kIo), L"2 K");
  EXPECT_EQ(Cell(child, ProcessColumn::kGdiObjects), L"33");
  EXPECT_EQ(Cell(child, ProcessColumn::kUserObjects), L"44");
  const int services = RowOf(L"mockservices.exe");
  EXPECT_EQ(Cell(services, ProcessColumn::kPrivateBytes), L"3 K");
  EXPECT_EQ(Cell(services, ProcessColumn::kCpu), L"") << "a rate of 0";
  EXPECT_EQ(Cell(services, ProcessColumn::kIo), L"");
  const int denied = RowOf(L"mockdenied.exe");
  EXPECT_EQ(Cell(denied, ProcessColumn::kUser), L"access denied");
  EXPECT_EQ(Cell(denied, ProcessColumn::kGdiObjects), L"access denied");
  const int interrupts = RowOf(L"Interrupts");
  EXPECT_EQ(Cell(interrupts, ProcessColumn::kPid), L"");
  EXPECT_EQ(Cell(interrupts, ProcessColumn::kPrivateBytes), L"");
  EXPECT_EQ(Cell(interrupts, ProcessColumn::kUser), L"");

  // Each level indents by one icon width.
  const auto icon_left = [this](int row) {
    RECT icon{};
    static_cast<void>(ListView_GetItemRect(list(), row, &icon, LVIR_ICON));
    return icon.left;
  };
  const int step = app().window().icons()->side();
  EXPECT_EQ(icon_left(child) - icon_left(services), step);
  EXPECT_EQ(icon_left(RowOf(L"mockdeep.exe")) - icon_left(services), 2 * step);

  // The account name arrives from its lookup thread, in a later snapshot.
  ASSERT_TRUE(Pump([this, child] {
    if (Cell(child, ProcessColumn::kUser) == kMockUser) {
      return true;
    }
    TakeSnapshot();
    return false;
  }));
}

TEST_F(ProcessesTabTest, HeaderClicksAndCtrlTSwitchOrder) {
  StartWith(FewProcesses());
  const auto order = [this] { return app().processes().state().order; };
  const auto arrow = [this](ProcessColumn column) {
    HDITEMW item{};
    item.mask = HDI_FORMAT;
    static_cast<void>(
        Header_GetItem(ListView_GetHeader(list()), page().columns().IndexOf(column), &item));
    return item.fmt & (HDF_SORTUP | HDF_SORTDOWN);
  };
  EXPECT_EQ(arrow(ProcessColumn::kName), 0) << "the tree has no sort column";
  ClickHeader(ProcessColumn::kPid);
  EXPECT_EQ(arrow(ProcessColumn::kPid), HDF_SORTUP);
  ClickHeader(ProcessColumn::kPid);
  EXPECT_EQ(arrow(ProcessColumn::kPid), HDF_SORTDOWN);
  ASSERT_TRUE(Arranged([this] { return Cell(0, ProcessColumn::kPid) == L"1100"; }));
  EXPECT_EQ(Cell(RowCount() - 1, ProcessColumn::kName), L"Interrupts") << "no PID: last";

  // Ctrl+T: the tree again.
  Press(list(), L'T', true);
  EXPECT_EQ(order(), snapshot::ProcessOrder{});
  EXPECT_EQ(arrow(ProcessColumn::kPid), 0);
  ASSERT_TRUE(Arranged([this] { return RowOf(L"mockchild.exe") == 4; }));

  // The Process header: ascending, descending, tree.
  ClickHeader(ProcessColumn::kName);
  ClickHeader(ProcessColumn::kName);
  ASSERT_TRUE(Arranged([this] { return RowOf(L"Interrupts") == RowCount() - 1; }));
  EXPECT_EQ(arrow(ProcessColumn::kName), HDF_SORTDOWN);
  ClickHeader(ProcessColumn::kName);
  EXPECT_EQ(order(), snapshot::ProcessOrder{});
  const UINT tree = GetMenuState(GetMenu(app().window().hwnd()),
                                 static_cast<UINT>(CommandId::kProcessTree), MF_BYCOMMAND);
  EXPECT_NE(tree & MF_CHECKED, 0U);
}

TEST_F(ProcessesTabTest, TheFilterShowsMatchesAncestorsAndTheCount) {
  StartWith(FewProcesses());
  static_cast<void>(SetWindowTextW(page().filter(), L"DEEP"));
  EXPECT_EQ(app().processes().state().filter, L"DEEP");
  ASSERT_TRUE(Arranged([this] { return RowCount() == 3; }));
  EXPECT_EQ(Names(),
            (std::vector<std::wstring>{L"mockservices.exe", L"mockchild.exe", L"mockdeep.exe"}));
  EXPECT_EQ(TextOf(page().count()), L"1 process") << "ancestors are not counted";
  {
    const CapturedWindow captured(list());
    ASSERT_TRUE(captured.ok());
    const Range ancestor = NameRange(captured, list(), 0);
    const Range match = NameRange(captured, list(), 2);
    EXPECT_GT(ancestor.darkest, match.darkest) << "dark text on light: the ancestor's is dimmer";
    // The rows the filter took away are erased.
    RECT client{};
    static_cast<void>(GetClientRect(list(), &client));
    POINT below{.x = client.right / 2, .y = client.bottom / 2};
    static_cast<void>(ClientToScreen(list(), &below));
    EXPECT_EQ(captured.At(below), app().theme().palette().field);
  }
  // Clear empties the box and shows every row.
  static_cast<void>(SendMessageW(page().clear(), BM_CLICK, 0, 0));
  EXPECT_EQ(TextOf(page().filter()), L"");
  ASSERT_TRUE(Arranged([this] { return RowCount() == 7; }));
}

// A filter applied far down a long list shows its rows from the top; taken away, the selected row
// is on screen.
TEST_F(ProcessesTabTest, AFilterShowsItsFirstRowsOrTheSelectedOne) {
  constexpr int kFar = 1500;
  StartWith(ManyMockProcesses(kManyRows, L""));
  app().processes().SortBy(ProcessColumn::kName);
  ASSERT_TRUE(Arranged([this] { return RowOf(L"mockproc0001.exe") == 1; }));
  static_cast<void>(ListView_EnsureVisible(list(), kFar, FALSE));
  ASSERT_GT(ListView_GetTopIndex(list()), 0);
  static_cast<void>(SetWindowTextW(page().filter(), L"mockproc000"));
  ASSERT_TRUE(Arranged([this] { return RowCount() == 9; }));
  EXPECT_EQ(ListView_GetTopIndex(list()), 0);

  ListView_SetItemState(list(), 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
  static_cast<void>(SetWindowTextW(page().filter(), L""));
  ASSERT_TRUE(Arranged([this] { return std::cmp_greater(RowCount(), kManyRows); }));
  static_cast<void>(ListView_EnsureVisible(list(), kFar, FALSE));
  static_cast<void>(SetWindowTextW(page().filter(), L"mockproc"));
  ASSERT_TRUE(Arranged([this] { return std::cmp_equal(RowCount(), kManyRows); }));
  EXPECT_NE(ListView_IsItemVisible(list(), Selected()), FALSE) << "row " << Selected();
}

// A held key repeats WM_KEYDOWN: the shortcut runs on the press alone.
TEST_F(ProcessesTabTest, AHeldShortcutRunsOnce) {
  StartWith(FewProcesses());
  static_cast<void>(SetFocus(list()));
  Press(list(), VK_SPACE, false);
  for (int i = 0; i < 2; ++i) {
    Press(list(), VK_SPACE, false, true);
    EXPECT_EQ(app().processes().state().updates, controllers::UpdateMode::kPaused) << i;
  }
  ClickHeader(ProcessColumn::kPid);
  Press(list(), L'T', true, true);
  EXPECT_EQ(app().processes().state().order.column, ProcessColumn::kPid);
  Press(list(), L'T', true);
  EXPECT_EQ(app().processes().state().order, snapshot::ProcessOrder{});
}

// A counts call that fails with ERROR_INVALID_PARAMETER is not an exited process; a process of
// another session has its own word.
TEST(CellTextTest, AFailedCountNamesItsReason) {
  constexpr std::uint32_t kInvalidParameter = 87;
  CellWords words;
  words.exited = L"process exited";
  words.other_session = L"other session";
  words.failed = L"unavailable (error {})";
  snapshot::ProcessRow row;
  row.gui_objects = std::unexpected(Error::Win32(kInvalidParameter, L"GetGuiResources"));
  EXPECT_EQ(CellText(row, ProcessColumn::kGdiObjects, words), L"unavailable (error 87)");
  row.gui_objects = std::unexpected(Error::Win32(snapshot::kErrorOtherSession, L"mock"));
  EXPECT_EQ(CellText(row, ProcessColumn::kUserObjects, words), L"other session");
  row.open_error = Error::Win32(kInvalidParameter, L"OpenProcess(4)");
  row.gui_objects = std::unexpected(*row.open_error);
  EXPECT_EQ(CellText(row, ProcessColumn::kGdiObjects, words), L"process exited");
}

// Start Time: the create time in the current zone, as SystemTimeToTzSpecificLocalTime gives it,
// a time before 1970 included; blank for 0.
TEST(CellTextTest, TheStartTimeIsLocalAndBlankWhenUnknown) {
  constexpr std::uint64_t kCreated = 134420628300000000;  // 2026-12-18T10:20:30Z.
  constexpr std::uint64_t kSecondDay = 864000000000;      // 1601-01-02T00:00:00Z.
  constexpr unsigned kHighShift = 32;
  const CellWords words{};
  snapshot::ProcessRow row;
  EXPECT_EQ(CellText(row, ProcessColumn::kStartTime, words), L"");
  for (const std::uint64_t created : {kCreated, kSecondDay}) {
    const FILETIME file{.dwLowDateTime = static_cast<DWORD>(created & 0xFFFFFFFFU),
                        .dwHighDateTime = static_cast<DWORD>(created >> kHighShift)};
    SYSTEMTIME utc{};
    SYSTEMTIME local{};
    ASSERT_NE(FileTimeToSystemTime(&file, &utc), FALSE);
    ASSERT_NE(SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local), FALSE);
    row.key.create_time = created;
    EXPECT_EQ(CellText(row, ProcessColumn::kStartTime, words),
              std::format(L"{:04}-{:02}-{:02} {:02}:{:02}:{:02}", local.wYear, local.wMonth,
                          local.wDay, local.wHour, local.wMinute, local.wSecond));
  }
}

// Space belongs to the filter while it has the focus, and pauses elsewhere.
TEST_F(ProcessesTabTest, SpaceInTheFilterTypesASpace) {
  StartWith(FewProcesses());
  static_cast<void>(SetFocus(page().filter()));
  Press(page().filter(), VK_SPACE, false);
  ASSERT_TRUE(Pump([this] { return TextOf(page().filter()) == L" "; }));
  EXPECT_EQ(app().processes().state().updates, controllers::UpdateMode::kLive);
  Press(list(), VK_SPACE, false);
  EXPECT_EQ(app().processes().state().updates, controllers::UpdateMode::kPaused);
}

TEST_F(ProcessesTabTest, PauseFreezesTheRowsAndShowsPaused) {
  StartWith(FewProcesses());
  const HWND paused = app().window().paused();
  const HWND toolbar = app().window().toolbar();
  const auto id = static_cast<WPARAM>(CommandId::kPauseUpdates);
  EXPECT_EQ(IsWindowVisible(paused), FALSE);
  Command(static_cast<int>(CommandId::kPauseUpdates));
  ASSERT_TRUE(Pump([paused] { return IsWindowVisible(paused) != FALSE; }));
  EXPECT_EQ(TextOf(paused), L"Paused");
  EXPECT_NE(SendMessageW(toolbar, TB_ISBUTTONCHECKED, id, 0), 0);
  EXPECT_NE(GetMenuState(GetMenu(app().window().hwnd()), static_cast<UINT>(id), MF_BYCOMMAND) &
                MF_CHECKED,
            0U);

  const std::shared_ptr<const snapshot::ArrangedRows> frozen = page().rows();
  processes().Set({});
  const std::uint64_t takes = processes().takes();
  StartTimer(kFastTimer);
  ASSERT_TRUE(Pump([this, takes] { return processes().takes() >= takes + 3; }));
  EXPECT_EQ(page().rows(), frozen);
  // A choice applies to the frozen rows.
  Command(static_cast<int>(CommandId::kShowPseudoRows));
  ASSERT_TRUE(Arranged([this] { return RowCount() == 5; }));
  EXPECT_EQ(RowOf(L"Interrupts"), -1);
  EXPECT_EQ(page().rows()->processes, frozen->processes);

  Command(static_cast<int>(CommandId::kPauseUpdates));
  ASSERT_TRUE(Pump([this] { return RowCount() == 1; })) << "System alone, the pseudo rows hidden";
  EXPECT_EQ(IsWindowVisible(paused), FALSE);
  EXPECT_EQ(SendMessageW(toolbar, TB_ISBUTTONCHECKED, id, 0), 0);
}

TEST_F(ProcessesTabTest, TheSelectionFollowsItsKey) {
  StartWith(FewProcesses());
  const int before = RowOf(L"mockdeep.exe");
  ListView_SetItemState(list(), before, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
  EXPECT_EQ(app().processes().state().selection, kDeep);
  // A new process above it moves its row.
  std::vector<MockProcess> more = FewProcesses();
  MockProcess early;
  early.key = kEarly;
  early.name = L"mockearly.exe";
  more.push_back(early);
  processes().Set(more);
  TakeSnapshot();
  EXPECT_EQ(RowOf(L"mockdeep.exe"), before + 1);
  EXPECT_EQ(Selected(), before + 1);
  EXPECT_EQ(app().processes().state().selection, kDeep);
  // Filtered out, no row is selected, and the selection comes back with its row.
  static_cast<void>(SetWindowTextW(page().filter(), L"early"));
  ASSERT_TRUE(Arranged([this] { return RowCount() == 1; }));
  EXPECT_EQ(Selected(), -1);
  static_cast<void>(SetWindowTextW(page().filter(), L""));
  ASSERT_TRUE(Arranged([this] { return RowCount() == 8; }));
  EXPECT_EQ(Selected(), before + 1);
  // Its process exits.
  processes().Set({early});
  TakeSnapshot();
  EXPECT_EQ(Selected(), -1);
  EXPECT_FALSE(app().processes().state().selection);
}

// Typing in the list finds the next name with that start.
TEST_F(ProcessesTabTest, TypingFindsARowByItsName) {
  StartWith(FewProcesses());
  std::wstring text = L"MOCKD";
  LVFINDINFOW find{};
  find.flags = LVFI_STRING | LVFI_PARTIAL;
  find.psz = text.c_str();
  EXPECT_EQ(ListView_FindItem(list(), -1, &find), RowOf(L"mockdeep.exe"));
  text = L"nosuchname";
  find.psz = text.c_str();
  EXPECT_EQ(ListView_FindItem(list(), -1, &find), -1);
}

TEST_F(ProcessesTabTest, TheFilterBorderAndScrollCornerFollowDark) {
  StartWith(ManyMockProcesses(kManyRows, L""), settings::ThemeSetting::kDark);
  // Wide columns: both scroll bars show.
  static_cast<void>(ListView_SetColumnWidth(list(), 0, 4 * GetSystemMetrics(SM_CXSCREEN)));
  const HWND filter = page().filter();
  const auto border = [filter] {
    RECT frame{};
    static_cast<void>(GetWindowRect(filter, &frame));
    return CapturedWindow(filter).At(
        POINT{.x = frame.left, .y = frame.top + ((frame.bottom - frame.top) / 2)});
  };
  const COLORREF line = app().theme().palette().line;
  EXPECT_EQ(border(), line);
  static_cast<void>(SetFocus(filter));
  EXPECT_EQ(border(), line) << "with the focus";

  SCROLLBARINFO across{};
  across.cbSize = sizeof(SCROLLBARINFO);
  SCROLLBARINFO down = across;
  ASSERT_NE(GetScrollBarInfo(list(), OBJID_HSCROLL, &across), FALSE);
  ASSERT_NE(GetScrollBarInfo(list(), OBJID_VSCROLL, &down), FALSE);
  ASSERT_EQ((across.rgstate[0] | down.rgstate[0]) & STATE_SYSTEM_INVISIBLE, 0U);
  const POINT corner{.x = (down.rcScrollBar.left + down.rcScrollBar.right) / 2,
                     .y = (across.rcScrollBar.top + across.rcScrollBar.bottom) / 2};
  EXPECT_EQ(CapturedWindow(list()).At(corner), app().theme().palette().window);
}

// Hidden, the tab arranges nothing; shown again, it has the newest pair.
TEST_F(ProcessesTabTest, AHiddenTabCatchesUpWhenItShows) {
  StartWith(FewProcesses());
  Command(static_cast<int>(CommandId::kTab2));
  ASSERT_TRUE(Pump([this] { return IsWindowVisible(page().hwnd()) == FALSE; }));
  const std::shared_ptr<const snapshot::ArrangedRows> before = page().rows();
  processes().Set({});
  const std::uint64_t takes = processes().takes();
  StartTimer(kFastTimer);
  ASSERT_TRUE(Pump([this, takes] { return processes().takes() >= takes + 3; }));
  EXPECT_EQ(page().rows(), before);
  Command(static_cast<int>(CommandId::kTab1));
  ASSERT_TRUE(Pump([this] { return RowCount() == 3; })) << "Idle, System and Interrupts";
}

}  // namespace
}  // namespace qi::ui::test
