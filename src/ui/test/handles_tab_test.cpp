// The Handles tab and the lower pane over the real handle service: a search that finds this
// process's file by name, Cancel, a theme switch with rows shown, GDI and USER counts over 50 tab
// switches with rows shown, searches and an Auto-refresh over the whole system under the stall
// check, Find Handle or DLL, the lower pane following the selection, the three context menus held
// open past 100 ms, and both handle views made after the first show in the theme of the moment.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gdi_settle.h"
#include "gui_fixture.h"
#include "mock_processes.h"
#include "qi/common/process_key.h"
#include "qi/controllers/handles_controller.h"
#include "qi/controllers/process_handles_controller.h"
#include "qi/services/handle_service.h"
#include "qi/settings/settings.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/ui/handles_page.h"
#include "qi/ui/handles_pane.h"
#include "qi/ui/main_window.h"
#include "search_tab_fixture.h"

namespace qi::ui::test {
namespace {

using controllers::SearchState;
using services::HandleColumn;

constexpr std::size_t kClassLength = 64;

// Refuses the search pages and the lower pane while the main window is hidden, as it is during the
// open. No CALLBACK: x64 and ARM64 have one calling convention, and Semgrep's C++ parser stops at
// CALLBACK here.
LRESULT RefuseHandleViewsWhileHidden(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HCBT_CREATEWND) {
    std::array<wchar_t, kClassLength> name{};
    static_cast<void>(
        GetClassNameW(std::bit_cast<HWND>(wparam), name.data(), static_cast<int>(name.size())));
    const std::wstring_view made(name.data());
    const HWND parent = std::bit_cast<const CBT_CREATEWNDW*>(lparam)->lpcs->hwndParent;
    if ((made == L"QInternalsHandlesPage" || made == L"QInternalsModulesPage" ||
         made == L"QInternalsLowerPane") &&
        IsWindowVisible(GetAncestor(parent, GA_ROOT)) == FALSE) {
      return 1;
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

class HandlesTabTest : public SearchTabTest {
 protected:
  [[nodiscard]] HandlesPage& handles() { return app().window().handles_page(); }
  [[nodiscard]] const controllers::HandlesState& state() { return app().handles().state(); }
  // A file this process holds open, named so no other handle matches it; `second` opens another
  // in the same folder (second_path()).
  void OpenMockFile(bool second = false) {
    std::filesystem::path& path = second ? second_path_ : path_;
    wil::unique_hfile& file = second ? second_file_ : file_;
    path = folder_.path() /
           std::format(L"qi-mock-{}-{}.txt", GetCurrentProcessId(), second ? L"b" : L"a");
    file.reset(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(file) << GetLastError();
  }
  [[nodiscard]] const std::filesystem::path& second_path() const noexcept { return second_path_; }
  // The Name cell of the Handles tab's selected row; empty for none.
  [[nodiscard]] std::wstring SelectedName() {
    return handles().CellText(ListView_GetNextItem(handles().list(), -1, LVNI_SELECTED),
                              HandleColumn::kName);
  }
  // A click on the Handles tab's header of `column`, as the list reports it.
  void ClickHandlesHeader(HandleColumn column) {
    NMLISTVIEW click{};
    click.hdr = {.hwndFrom = handles().list(),
                 .idFrom = static_cast<UINT_PTR>(GetDlgCtrlID(handles().list())),
                 .code = static_cast<UINT>(LVN_COLUMNCLICK)};
    click.iItem = -1;
    for (int i = 0; std::cmp_less(i, kHandlesTabColumns.size()); ++i) {
      if (kHandlesTabColumns.at(static_cast<std::size_t>(i)).column == column) {
        click.iSubItem = i;
      }
    }
    static_cast<void>(SendMessageW(handles().hwnd(), WM_NOTIFY,
                                   static_cast<WPARAM>(click.hdr.idFrom),
                                   std::bit_cast<LPARAM>(&click)));
  }
  // Types `pattern` into Find as the user does, presses Search and pumps until the search ends.
  void Search(const std::wstring& pattern, std::chrono::milliseconds bound = kSearchBound) {
    SendCommand(static_cast<int>(CommandId::kTab3));
    static_cast<void>(SetWindowTextW(handles().find(), pattern.c_str()));
    ASSERT_EQ(state().query.pattern, pattern);
    Click(handles().search());
    ASSERT_TRUE(Pump([this] { return state().search != SearchState::kSearching; }, bound));
  }
  // The display row whose Name cell holds `part`; -1 for none.
  [[nodiscard]] int RowNamed(const std::wstring& part) {
    for (int i = 0; std::cmp_less(i, handles().row_count()); ++i) {
      if (handles().CellText(i, HandleColumn::kName).contains(part)) {
        return i;
      }
    }
    return -1;
  }
  [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

 private:
  test_support::ScopedTempDir folder_;
  std::filesystem::path path_;
  wil::unique_hfile file_;
  std::filesystem::path second_path_;
  wil::unique_hfile second_file_;
};

TEST_F(HandlesTabTest, ASearchFindsThisProcesssFileByName) {
  OpenMockFile();
  Start();
  Search(path().filename().wstring());
  ASSERT_EQ(state().search, SearchState::kDone) << state().failure;
  const int row = RowNamed(path().filename().wstring());
  ASSERT_GE(row, 0);
  EXPECT_EQ(handles().CellText(row, HandleColumn::kPid), std::to_wstring(GetCurrentProcessId()));
  EXPECT_EQ(handles().CellText(row, HandleColumn::kType), L"File");
  EXPECT_TRUE(state().taken);
  EXPECT_EQ(app().handles().busy_count(), 0U);
  EXPECT_NE(IsWindowEnabled(handles().refresh()), FALSE);
}

TEST_F(HandlesTabTest, CancelEndsTheSearchCanceled) {
  Start();
  SendCommand(static_cast<int>(CommandId::kTab3));
  Click(handles().search());
  ASSERT_EQ(state().search, SearchState::kSearching);
  EXPECT_NE(IsWindowEnabled(handles().cancel()), FALSE);
  Click(handles().cancel());
  ASSERT_TRUE(Pump([this] { return state().search != SearchState::kSearching; }));
  EXPECT_EQ(state().search, SearchState::kCanceled);
  EXPECT_FALSE(IsWindowEnabled(handles().cancel()));
  Settle();
}

// A pattern refused as a regular expression says why and disables Search.
TEST_F(HandlesTabTest, ARefusedPatternSaysWhyAsItIsTyped) {
  Start();
  SendCommand(static_cast<int>(CommandId::kTab3));
  static_cast<void>(SendMessageW(handles().regex(), BM_SETCHECK, BST_CHECKED, 0));
  Click(handles().regex());
  ASSERT_TRUE(state().query.regex);
  static_cast<void>(SetWindowTextW(handles().find(), L"(mock"));
  ASSERT_TRUE(state().pattern_error);
  EXPECT_FALSE(IsWindowEnabled(handles().search()));
  constexpr std::size_t kTextLength = 256;
  std::wstring text(kTextLength, L'\0');
  text.resize(static_cast<std::size_t>(
      GetWindowTextW(handles().pattern_error(), text.data(), static_cast<int>(kTextLength))));
  EXPECT_EQ(text, L"Invalid regular expression at character 1: unbalanced parenthesis");
}

TEST_F(HandlesTabTest, AThemeSwitchKeepsTheRowsAndRestylesTheList) {
  OpenMockFile();
  Start();
  Search(path().filename().wstring());
  ASSERT_GE(RowNamed(path().filename().wstring()), 0);
  SwitchTheme(true);
  EXPECT_EQ(ListView_GetBkColor(handles().list()), app().theme().palette().field);
  EXPECT_GE(RowNamed(path().filename().wstring()), 0);
  SwitchTheme(false);
  EXPECT_EQ(ListView_GetBkColor(handles().list()), app().theme().palette().field);
}

// Switching away from the Handles tab and back with rows shown creates no GDI or USER object that
// stays.
TEST_F(HandlesTabTest, FiftyTabSwitchesWithRowsShownLeaveTheCountsFlat) {
  OpenMockFile();
  Start();
  Search(path().filename().wstring());
  ASSERT_GE(RowNamed(path().filename().wstring()), 0);
  Quiesce();
  const GdiSettle before = SettleGdi();
  const CountsGuard guard;
  for (int i = 0; i < kTabSwitches; ++i) {
    SendCommand(static_cast<int>(CommandId::kTab1));
    SendCommand(static_cast<int>(CommandId::kTab3));
    Quiesce();
  }
  const GdiSettle after = SettleGdi();
  RecordGdiReading(guard.counts(), guard.at());
  const std::wstring detail =
      std::format(L"before: {} | after: {}", SettleText(before), SettleText(after));
  guard.ExpectFlat(detail);
}

// Every handle of the system, the unnamed ones included: batches arrive for seconds, a second
// search replaces the first one's rows, and an Auto-refresh completion replaces them again. The
// stall check of the fixture fails a UI task over 100 ms.
TEST_F(HandlesTabTest, SearchesAndAnAutoRefreshOverTheWholeSystemStallNoUiTask) {
  constexpr int kFiveSeconds = 1;  // Its index in controllers::kAutoRefreshIntervals.
  Start();
  SendCommand(static_cast<int>(CommandId::kTab3));
  static_cast<void>(SendMessageW(handles().unnamed(), BM_SETCHECK, BST_CHECKED, 0));
  Click(handles().unnamed());
  ASSERT_TRUE(state().query.unnamed);
  Search(L"", kSystemBound);
  ASSERT_EQ(state().search, SearchState::kDone) << state().failure;
  EXPECT_GT(handles().row_count(), 0U);
  EXPECT_EQ(handles().row_count(), state().found);
  Search(L"", kSystemBound);
  ASSERT_EQ(state().search, SearchState::kDone) << state().failure;
  const std::optional<std::chrono::system_clock::time_point> taken = state().taken;
  Choose(handles().auto_refresh(), kFiveSeconds);
  ASSERT_EQ(state().auto_refresh, controllers::kAutoRefreshIntervals.at(kFiveSeconds));
  ASSERT_TRUE(Pump(
      [this, taken] {
        return state().taken != taken && state().search == SearchState::kDone &&
               state().background_count == 0;
      },
      kSystemBound))
      << "an Auto-refresh completed";
  EXPECT_EQ(handles().row_count(), state().found);
  Settle();
}

// Each context menu held open past 100 ms is no stall; Copy Name copies the row's name, Show
// Handles shows the lower pane.
TEST_F(HandlesTabTest, ContextMenusHeldOpenStallNoUiTask) {
  OpenMockFile();
  MockProcess own;
  own.key = OwnKey();
  own.name = L"qi_ui_gui_test.exe";
  StartWith({own});
  SendCommand(static_cast<int>(CommandId::kShowLowerPane));
  ASSERT_FALSE(app().processes().state().lower_pane);
  ASSERT_NO_FATAL_FAILURE(ContextMenu(list(), RowOf(own.name), {VK_DOWN, VK_RETURN}));
  ASSERT_TRUE(Pump([this] { return app().processes().state().lower_pane; })) << "Show Handles";
  HandlesPane& lower = app().window().handles_pane();
  ASSERT_TRUE(Pump([&lower] { return lower.row_count() > 0; }));
  ASSERT_NO_FATAL_FAILURE(ContextMenu(lower.list(), 0, {}));  // Closed without a choice.

  Search(path().filename().wstring());
  const int row = RowNamed(path().filename().wstring());
  ASSERT_GE(row, 0);
  ASSERT_NO_FATAL_FAILURE(ContextMenu(handles().list(), row, {VK_DOWN, VK_RETURN}));
  ASSERT_TRUE(Pump([this] { return ClipboardText().contains(path().filename().wstring()); }))
      << "Copy Name";

  // The menu key on the selected row, and the pane's menu, opened and closed again: every menu
  // and its items are destroyed.
  Quiesce();
  const GdiSettle before = SettleGdi();
  const CountsGuard guard;
  ASSERT_NO_FATAL_FAILURE(ContextMenu(handles().list(), std::nullopt, {}));
  ASSERT_NO_FATAL_FAILURE(ContextMenu(lower.list(), 0, {}));
  Quiesce();
  const GdiSettle after = SettleGdi();
  RecordGdiReading(guard.counts(), guard.at());
  const std::wstring detail =
      std::format(L"before: {} | after: {}", SettleText(before), SettleText(after));
  guard.ExpectFlat(detail);
  Settle();
}

// The selected handle stays selected across two sorts, a Refresh and an Auto-refresh.
TEST_F(HandlesTabTest, TheSelectionStaysOnTheSameHandle) {
  constexpr int kFiveSeconds = 1;  // Its index in controllers::kAutoRefreshIntervals.
  OpenMockFile();
  OpenMockFile(true);
  Start();
  const std::wstring folder = path().parent_path().filename().wstring();
  Search(folder);
  const int row = RowNamed(second_path().filename().wstring());
  ASSERT_GE(row, 0);
  ListView_SetItemState(handles().list(), row, LVIS_SELECTED | LVIS_FOCUSED,
                        LVIS_SELECTED | LVIS_FOCUSED);
  const std::wstring selected = SelectedName();
  ASSERT_TRUE(selected.contains(second_path().filename().wstring()));
  for (int i = 0; i < 2; ++i) {  // Ascending, then descending.
    ClickHandlesHeader(HandleColumn::kName);
    Settle();
    EXPECT_EQ(SelectedName(), selected) << "sort " << i;
  }
  Click(handles().refresh());
  ASSERT_TRUE(Pump([this] { return state().search == SearchState::kDone; }));
  Settle();
  EXPECT_EQ(SelectedName(), selected) << "Refresh";
  const std::optional<std::chrono::system_clock::time_point> taken = state().taken;
  Choose(handles().auto_refresh(), kFiveSeconds);
  ASSERT_TRUE(Pump([this, taken] {
    return state().taken != taken && state().search == SearchState::kDone &&
           state().background_count == 0;
  })) << "an Auto-refresh completed";
  EXPECT_EQ(SelectedName(), selected) << "Auto-refresh";
}

// Minimized, the lower pane starts no query for a new selection; restored, it queries it.
TEST_F(HandlesTabTest, AMinimizedWindowQueriesNothingUntilRestored) {
  MockProcess own;
  own.key = OwnKey();
  own.name = L"qi_ui_gui_test.exe";
  MockProcess other;
  other.key = kMockOnly;
  other.name = L"mockonly.exe";
  StartWith({own, other});
  ListView_SetItemState(list(), RowOf(own.name), LVIS_SELECTED | LVIS_FOCUSED,
                        LVIS_SELECTED | LVIS_FOCUSED);
  ASSERT_TRUE(
      Pump([this] { return app().process_handles().state().search == SearchState::kDone; }));
  static_cast<void>(ShowWindow(app().window().hwnd(), SW_MINIMIZE));
  ASSERT_TRUE(Pump([this] { return IsIconic(app().window().hwnd()) != FALSE; }));
  ListView_SetItemState(list(), RowOf(other.name), LVIS_SELECTED | LVIS_FOCUSED,
                        LVIS_SELECTED | LVIS_FOCUSED);
  PumpFor(kMenuHold);
  EXPECT_EQ(app().process_handles().state().process, kMockOnly);
  EXPECT_EQ(app().process_handles().state().search, SearchState::kIdle) << "no query minimized";
  static_cast<void>(ShowWindow(app().window().hwnd(), SW_RESTORE));
  ASSERT_TRUE(Pump([this] { return app().process_handles().state().search == SearchState::kDone; }))
      << "restored: the newest selection queried";
  Settle();
}

// The open makes neither handle view: a hook refuses both while the window is hidden. The lower
// pane is made after the first show, the Handles page when its tab is first selected, showing the
// state the controller published before.
TEST_F(HandlesTabTest, TheHandleViewsAreMadeAfterTheFirstShow) {
  const wil::unique_hhook refuse(
      SetWindowsHookExW(WH_CBT, &RefuseHandleViewsWhileHidden, nullptr, GetCurrentThreadId()));
  ASSERT_TRUE(refuse);
  Start();
  const HandlesPane& lower = app().window().handles_pane();
  ASSERT_NE(lower.list(), nullptr) << "made after the first show";
  EXPECT_NE(IsWindowVisible(lower.hwnd()), FALSE);
  EXPECT_EQ(handles().hwnd(), nullptr) << "not before its tab is selected";
  SendCommand(static_cast<int>(CommandId::kTab3));
  ASSERT_NE(handles().list(), nullptr);
  EXPECT_NE(IsWindowVisible(handles().hwnd()), FALSE);
  EXPECT_NE(IsWindowEnabled(handles().search()), FALSE);
  EXPECT_EQ(IsWindowEnabled(handles().refresh()), FALSE) << "no search yet";
  Settle();
}

// A theme set before a handle view is made styles it when it is made: the lower pane after a dark
// open, the Handles page after a switch.
TEST_F(HandlesTabTest, AThemeSetBeforeAHandleViewIsMadeStylesIt) {
  Start(settings::ThemeSetting::kDark);
  ASSERT_TRUE(app().theme().dark());
  EXPECT_EQ(ListView_GetBkColor(app().window().handles_pane().list()),
            app().theme().palette().field);
  SwitchTheme(false);
  SwitchTheme(true);
  ASSERT_EQ(handles().hwnd(), nullptr);
  SendCommand(static_cast<int>(CommandId::kTab3));
  ASSERT_NE(handles().list(), nullptr);
  EXPECT_EQ(ListView_GetBkColor(handles().list()), app().theme().palette().field);
  Settle();
}

TEST_F(HandlesTabTest, FindHandleOpensTheTabWithTheFocusInFind) {
  Start();
  static_cast<void>(SendMessageW(app().window().hwnd(), WM_ACTIVATE, WA_ACTIVE, 0));
  SendCommand(static_cast<int>(CommandId::kFindHandle));
  EXPECT_EQ(TabCtrl_GetCurSel(app().window().tabs()), kHandlesTab);
  EXPECT_TRUE(Pump([this] { return GetFocus() == handles().find(); }));
  EXPECT_NE(IsWindowVisible(handles().hwnd()), FALSE);
}

// The lower pane shows this process's handles once it is selected, none for a mock process
// without handles, and hides with View > Show Lower Pane.
TEST_F(HandlesTabTest, TheLowerPaneFollowsTheSelection) {
  OpenMockFile();
  MockProcess own;
  own.key = OwnKey();
  own.name = L"qi_ui_gui_test.exe";
  MockProcess other;
  other.key = kMockOnly;
  other.name = L"mockonly.exe";
  StartWith({own, other});
  HandlesPane& lower = app().window().handles_pane();
  ASSERT_NE(IsWindowVisible(lower.hwnd()), FALSE) << "shown at first launch";
  const auto select = [this](const std::wstring& name) {
    const int row = RowOf(name);
    ASSERT_GE(row, 0) << std::wstring(name);
    ListView_SetItemState(list(), row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
  };
  select(own.name);
  ASSERT_TRUE(Pump([this, &lower] {
    return app().process_handles().state().search == SearchState::kDone && lower.row_count() > 0;
  }));
  bool file_shown = false;
  for (int i = 0; std::cmp_less(i, lower.row_count()); ++i) {
    file_shown =
        file_shown || lower.CellText(i, HandleColumn::kName).contains(path().filename().wstring());
  }
  EXPECT_TRUE(file_shown);
  EXPECT_EQ(app().process_handles().busy_count(), 0U) << "the lower pane is never busy";

  select(other.name);
  ASSERT_TRUE(Pump([this] {
    return app().process_handles().state().process == kMockOnly &&
           app().process_handles().state().search != SearchState::kSearching;
  }));
  EXPECT_EQ(lower.row_count(), 0U);

  SendCommand(static_cast<int>(CommandId::kShowLowerPane));
  EXPECT_EQ(IsWindowVisible(lower.hwnd()), FALSE);
  EXPECT_FALSE(app().processes().state().lower_pane);
  Settle();
}

// A sorted result longer than a page, replaced as an Auto-refresh replaces it, keeps its top row
// and its selection.
TEST_F(HandlesTabTest, ASortedListKeepsItsPlaceAcrossAReplacement) {
  Start();
  SendCommand(static_cast<int>(CommandId::kTab3));
  // The view alone: no search runs.
  const auto show = [this](int first) {
    std::vector<services::FoundHandle> rows(kOrderedRows);
    for (services::FoundHandle& row : rows) {
      row.process = kMockOnly;
      row.handle = static_cast<std::uint64_t>(first);
      row.name = std::format(L"{}", first++);
    }
    handles().ShowRows(std::make_shared<const std::vector<services::FoundHandle>>(std::move(rows)),
                       LastFirst());
  };
  ExpectPlaceKept(handles().list(), show,
                  [this](int row) { return handles().CellText(row, HandleColumn::kName); });
  Settle();
}

// At the window's least size, under the banner of an unelevated run.
TEST_F(HandlesTabTest, ThePageFitsTheLeastWindowSize) {
  set_elevated(false);
  Start();
  ASSERT_NE(IsWindowVisible(app().window().banner().hwnd()), FALSE);
  SendCommand(static_cast<int>(CommandId::kTab3));
  ExpectLeastSizeFits(handles(), {handles().type(), handles().unnamed(), handles().in_modules()});
  Settle();
}

}  // namespace
}  // namespace qi::ui::test
