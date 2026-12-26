// The Modules tab and the lower pane's Modules view over the real module service: a search that
// finds this process's ntdll.dll, Cancel, the filters, a refused pattern, a theme switch with rows
// shown, GDI and USER counts over 50 tab switches with rows shown, searches and an Auto-refresh
// over the whole system under the stall check, the Handles tab's Modules button, the two context
// menu commands, a process whose modules could not be read, and the lower pane switched between
// Handles and Modules across selection changes. No test needs an elevated run: each reads this
// process, or counts what the run can read.

#include "qi/ui/modules_page.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gdi_settle.h"
#include "mock_processes.h"
#include "qi/controllers/handles_controller.h"
#include "qi/controllers/modules_controller.h"
#include "qi/controllers/process_handles_controller.h"
#include "qi/controllers/process_modules_controller.h"
#include "qi/native/text.h"
#include "qi/services/module_service.h"
#include "qi/settings/settings.h"
#include "qi/snapshot/module_snapshot.h"
#include "qi/ui/handles_page.h"
#include "qi/ui/handles_pane.h"
#include "qi/ui/main_window.h"
#include "qi/ui/module_cells.h"
#include "qi/ui/modules_pane.h"
#include "search_tab_fixture.h"

namespace qi::ui::test {
namespace {

using controllers::SearchState;
using services::ModuleColumn;

constexpr const wchar_t* kOwnName = L"qi_ui_gui_test.exe";
constexpr const wchar_t* kNtdll = L"\\ntdll.dll";
constexpr int kFiveSeconds = 1;  // Its index in controllers::kAutoRefreshIntervals.

[[nodiscard]] MockProcess OwnProcess() {
  MockProcess own;
  own.key = OwnKey();
  own.name = kOwnName;
  return own;
}

class ModulesTabTest : public SearchTabTest {
 protected:
  [[nodiscard]] ModulesPage& modules() { return app().window().modules_page(); }
  [[nodiscard]] const controllers::ModulesState& state() { return app().modules().state(); }
  // Presses Search and pumps until the search ends.
  void RunSearch(std::chrono::milliseconds bound = kSearchBound) {
    Click(modules().search());
    ASSERT_TRUE(Pump([this] { return state().search != SearchState::kSearching; }, bound));
    ASSERT_EQ(state().search, SearchState::kDone) << state().failure;
  }
  // Types `pattern` into Find as the user does, and searches.
  void Search(const std::wstring& pattern, std::chrono::milliseconds bound = kSearchBound) {
    SendCommand(static_cast<int>(CommandId::kTab4));
    static_cast<void>(SetWindowTextW(modules().find(), pattern.c_str()));
    ASSERT_EQ(state().query.pattern, pattern);
    RunSearch(bound);
  }
  // This process's display row whose Path cell ends with `name`, without case; -1 for none.
  [[nodiscard]] int OwnRow(const std::wstring& name) {
    const std::wstring pid = std::to_wstring(GetCurrentProcessId());
    for (int i = 0; std::cmp_less(i, modules().row_count()); ++i) {
      const std::wstring path = modules().CellText(i, ModuleColumn::kPath);
      if (modules().CellText(i, ModuleColumn::kPid) == pid && path.size() >= name.size() &&
          native::EqualsIgnoringCase(std::wstring_view(path).substr(path.size() - name.size()),
                                     name)) {
        return i;
      }
    }
    return -1;
  }
};

TEST_F(ModulesTabTest, ASearchFindsThisProcesssNtdll) {
  Start();
  Search(kNtdll);
  const int row = OwnRow(kNtdll);
  ASSERT_GE(row, 0);
  EXPECT_TRUE(modules().CellText(row, ModuleColumn::kBase).starts_with(L"0x00007FF"));
  EXPECT_EQ(modules().CellText(row, ModuleColumn::kKind), L"Image");
  EXPECT_FALSE(modules().CellText(row, ModuleColumn::kSize).empty());
  EXPECT_FALSE(modules().CellText(row, ModuleColumn::kLoadCount).empty());
  EXPECT_FALSE(modules().CellText(row, ModuleColumn::kLoadReason).empty());
  EXPECT_TRUE(state().taken);
  EXPECT_EQ(app().modules().busy_count(), 0U);
  EXPECT_NE(IsWindowEnabled(modules().refresh()), FALSE);

  SendCommand(static_cast<int>(CommandId::kShowNtPaths));
  EXPECT_TRUE(modules().CellText(row, ModuleColumn::kPath).starts_with(L"\\Device\\"));
}

TEST_F(ModulesTabTest, CancelEndsTheSearchCanceled) {
  Start();
  SendCommand(static_cast<int>(CommandId::kTab4));
  EXPECT_EQ(IsWindowEnabled(modules().cancel()), FALSE);
  Click(modules().search());
  ASSERT_EQ(state().search, SearchState::kSearching);
  EXPECT_EQ(app().modules().busy_count(), 1U) << "a user's search";
  EXPECT_NE(IsWindowEnabled(modules().cancel()), FALSE);
  Click(modules().cancel());
  ASSERT_TRUE(Pump([this] { return state().search != SearchState::kSearching; }));
  EXPECT_EQ(state().search, SearchState::kCanceled);
  EXPECT_EQ(IsWindowEnabled(modules().cancel()), FALSE);
  Settle();
}

// The check boxes are the query's filters, and a refused pattern says why and disables Search.
TEST_F(ModulesTabTest, TheFindBarSetsTheQuery) {
  Start();
  SendCommand(static_cast<int>(CommandId::kTab4));
  EXPECT_EQ(SendMessageW(modules().mapped_views(), BM_GETCHECK, 0, 0), BST_CHECKED);
  EXPECT_EQ(SendMessageW(modules().relocated_only(), BM_GETCHECK, 0, 0), BST_UNCHECKED);
  static_cast<void>(SendMessageW(modules().mapped_views(), BM_CLICK, 0, 0));
  static_cast<void>(SendMessageW(modules().relocated_only(), BM_CLICK, 0, 0));
  EXPECT_FALSE(state().query.mapped_views);
  EXPECT_TRUE(state().query.relocated_only);
  static_cast<void>(SendMessageW(modules().regex(), BM_CLICK, 0, 0));
  static_cast<void>(SetWindowTextW(modules().find(), L"(mock"));
  ASSERT_TRUE(state().pattern_error);
  EXPECT_EQ(IsWindowEnabled(modules().search()), FALSE);
  static_cast<void>(SetWindowTextW(modules().find(), L"mock$"));
  EXPECT_FALSE(state().pattern_error);
  EXPECT_NE(IsWindowEnabled(modules().search()), FALSE);
}

TEST_F(ModulesTabTest, AThemeSwitchKeepsTheRowsAndRestylesTheList) {
  Start();
  Search(kNtdll);
  ASSERT_GE(OwnRow(kNtdll), 0);
  SwitchTheme(true);
  EXPECT_EQ(ListView_GetBkColor(modules().list()), app().theme().palette().field);
  EXPECT_GE(OwnRow(kNtdll), 0);
  SwitchTheme(false);
  EXPECT_EQ(ListView_GetBkColor(modules().list()), app().theme().palette().field);
}

// Switching away from the Modules tab and back with rows shown creates no GDI or USER object that
// stays.
TEST_F(ModulesTabTest, FiftyTabSwitchesWithRowsShownLeaveTheCountsFlat) {
  Start();
  Search(kNtdll);
  ASSERT_GT(modules().row_count(), 0U);
  Quiesce();
  const GdiSettle before = SettleGdi();
  const CountsGuard guard;
  for (int i = 0; i < kTabSwitches; ++i) {
    SendCommand(static_cast<int>(CommandId::kTab1));
    SendCommand(static_cast<int>(CommandId::kTab4));
    Quiesce();
  }
  const GdiSettle after = SettleGdi();
  RecordGdiReading(guard.counts(), guard.at());
  const std::wstring detail =
      std::format(L"before: {} | after: {}", SettleText(before), SettleText(after));
  guard.ExpectFlat(detail);
}

// Every module of the system, sorted by path: a second search replaces the first one's rows, and
// an Auto-refresh completion replaces them again. The stall check of the fixture fails a UI task
// over 100 ms.
TEST_F(ModulesTabTest, SearchesAndAnAutoRefreshOverTheWholeSystemStallNoUiTask) {
  Start();
  Search(L"", kSystemBound);
  EXPECT_GT(modules().row_count(), 0U);
  app().modules().SortBy(ModuleColumn::kPath);
  Settle();
  Search(L"", kSystemBound);
  EXPECT_GE(modules().row_count(), state().found) << "also the processes not read";
  RecordProperty("modules_found", static_cast<int>(state().found));
  const std::optional<std::chrono::system_clock::time_point> taken = state().taken;
  Choose(modules().auto_refresh(), kFiveSeconds);
  ASSERT_EQ(state().auto_refresh, controllers::kAutoRefreshIntervals.at(kFiveSeconds));
  ASSERT_TRUE(
      Pump([this, taken] { return state().taken != taken && state().background_count == 0; },
           kSystemBound))
      << "an Auto-refresh completed";
  EXPECT_EQ(app().modules().busy_count(), 0U);
  Settle();
}

// The Handles tab's Modules button takes Find's pattern to the Modules tab and searches there.
TEST_F(ModulesTabTest, TheHandlesTabsPatternIsSearchedInModules) {
  Start();
  SendCommand(static_cast<int>(CommandId::kFindHandle));
  HandlesPage& handles = app().window().handles_page();
  static_cast<void>(SetWindowTextW(handles.find(), kNtdll));
  Click(handles.in_modules());
  EXPECT_EQ(TabCtrl_GetCurSel(app().window().tabs()), kModulesTab);
  EXPECT_EQ(state().query.pattern, kNtdll);
  EXPECT_EQ(app().handles().state().search, SearchState::kIdle) << "no handle search";
  ASSERT_TRUE(Pump([this] { return state().search == SearchState::kDone; }, kSearchBound));
  EXPECT_GE(OwnRow(kNtdll), 0);
}

// Copy Path copies the path; Open File Location passes the file to the shell, from a worker, and
// is disabled for a row without one.
TEST_F(ModulesTabTest, TheContextMenuCopiesThePathAndOpensItsFolder) {
  Start();
  Search(kNtdll);
  const int row = OwnRow(kNtdll);
  ASSERT_GE(row, 0);
  const std::wstring path = modules().CellText(row, ModuleColumn::kPath);
  ASSERT_NO_FATAL_FAILURE(ContextMenu(modules().list(), row, {VK_DOWN, VK_RETURN}));
  ASSERT_TRUE(Pump([&path] { return ClipboardText() == path; })) << "Copy Path";
  ASSERT_NO_FATAL_FAILURE(ContextMenu(modules().list(), row, {VK_DOWN, VK_DOWN, VK_RETURN}));
  ASSERT_TRUE(Pump([this] { return !launcher().shown().empty(); })) << "Open File Location";
  ASSERT_EQ(launcher().shown().size(), 1U);
  EXPECT_TRUE(native::EqualsIgnoringCase(launcher().shown().front(), path));
  EXPECT_EQ(menu_disabled(), (std::vector<bool>{false, false, false})) << "and Verify Signature";
  Settle();

  services::FoundModule no_file;
  no_file.process_name = L"mockholder.exe";
  no_file.path = L"\\Device\\MockVolume\\a.dll";
  services::FoundModule failed;
  failed.process_name = L"mockdenied.exe";
  failed.failure = L"mock open";
  modules().ShowRows(std::make_shared<const std::vector<services::FoundModule>>(
                         std::vector<services::FoundModule>{no_file, failed}),
                     {});
  ASSERT_NO_FATAL_FAILURE(ContextMenu(modules().list(), 0, {VK_ESCAPE}));
  EXPECT_EQ(menu_disabled(), (std::vector<bool>{false, true})) << "no file";
  ASSERT_NO_FATAL_FAILURE(ContextMenu(modules().list(), 1, {VK_ESCAPE}));
  EXPECT_EQ(menu_disabled(), (std::vector<bool>{true, true})) << "the Path cell is the reason";
  Settle();
}

// A sorted result longer than a page, replaced as a search replaces it, keeps its top row and its
// selection.
TEST_F(ModulesTabTest, ASortedListKeepsItsPlaceAcrossAReplacement) {
  Start();
  SendCommand(static_cast<int>(CommandId::kTab4));
  // The view alone: no search runs.
  const auto show = [this](int first) {
    std::vector<services::FoundModule> rows(kOrderedRows);
    for (services::FoundModule& row : rows) {
      row.row.process = kMockOnly;
      row.row.base = static_cast<std::uint64_t>(first);
      row.path = std::format(L"{}", first++);
    }
    modules().ShowRows(std::make_shared<const std::vector<services::FoundModule>>(std::move(rows)),
                       LastFirst());
  };
  ExpectPlaceKept(modules().list(), show,
                  [this](int row) { return modules().CellText(row, ModuleColumn::kPath); });
  Settle();
}

TEST_F(ModulesTabTest, APinnedModulesLoadCountIsAWord) {
  Start();
  const ModuleCellWords words = ModuleCellWords::Load();
  services::FoundModule module;
  const auto count = [&module, &words] {
    return ModuleCellText(module, ModuleColumn::kLoadCount, false, words);
  };
  module.row.load_count = snapshot::kPinnedLoadCount;
  EXPECT_EQ(count(), L"pinned");
  module.row.load_count = snapshot::kPinnedLoadCount - 1;
  EXPECT_EQ(count(), L"4294967294");
}

// A row whose path is another file than the mapped one says so in its description too: the Path
// cell can be cut. An empty Verified cell says why.
TEST_F(ModulesTabTest, ARowDescriptionNamesTheMappedFile) {
  Start();
  const ModuleCellWords words = ModuleCellWords::Load();
  services::FoundModule module;
  module.row.nt_path = LR"(\Device\MockVolume\b.dll)";
  module.path = LR"(C:\mock\a.dll)";
  module.mapped_file = LR"(C:\mock\b.dll)";
  EXPECT_EQ(ModuleDescription(module, words, words.signature_unchecked),
            L"the path the process reports is not the mapped file, C:\\mock\\b.dll, signature not "
            L"checked: the search ran without Verify");
  module.mapped_file.clear();
  EXPECT_EQ(ModuleDescription(module, words, {}), L"");
}

// At the window's least size, under the banner of an unelevated run.
TEST_F(ModulesTabTest, ThePageFitsTheLeastWindowSize) {
  set_elevated(false);
  Start();
  ASSERT_NE(IsWindowVisible(app().window().banner().hwnd()), FALSE);
  SendCommand(static_cast<int>(CommandId::kTab4));
  ExpectLeastSizeFits(modules(), {modules().mapped_views(), modules().relocated_only(),
                                  modules().verify(), modules().unverified_only()});
  Settle();
}

[[nodiscard]] std::wstring StatusText(const ModulesPage& page) {
  constexpr std::size_t kTextLength = 256;
  std::wstring text(kTextLength, L'\0');
  text.resize(static_cast<std::size_t>(
      GetWindowTextW(page.status(), text.data(), static_cast<int>(kTextLength))));
  return text;
}

// A process whose modules could not be read has a row with the reason, System's withheld driver
// list included, and the progress row counts them.
TEST_F(ModulesTabTest, AFailedProcessSaysWhy) {
  Start();
  SendCommand(static_cast<int>(CommandId::kTab4));
  services::FoundModule denied;
  denied.process_name = L"mockdenied.exe";
  denied.row.process = kMockOnly;
  denied.failure = L"mock open";
  services::FoundModule system;
  system.process_name = L"System";
  system.failure = L"mock list";
  system.drivers_withheld = true;
  // The view alone: no search runs.
  modules().ShowRows(std::make_shared<const std::vector<services::FoundModule>>(
                         std::vector<services::FoundModule>{denied, system}),
                     {});
  controllers::ModulesState failed = state();
  failed.search = SearchState::kDone;
  failed.failures.resize(2);
  modules().ShowState(failed);
  EXPECT_EQ(modules().CellText(0, ModuleColumn::kProcess), L"mockdenied.exe");
  EXPECT_EQ(modules().CellText(0, ModuleColumn::kPath), L"(modules unavailable: mock open)");
  EXPECT_EQ(modules().CellText(0, ModuleColumn::kBase), L"");
  EXPECT_EQ(modules().CellText(1, ModuleColumn::kPath),
            L"(modules unavailable: run as administrator to list the drivers)");
  EXPECT_EQ(modules().DescribeRow(1), modules().CellText(1, ModuleColumn::kPath));
  EXPECT_EQ(StatusText(modules()), L"2 processes could not be read");
}

// The status says which of System's mapped files the list leaves out, after the failed processes.
TEST_F(ModulesTabTest, TheStatusSaysWhatOfSystemsMappedFilesIsMissing) {
  using snapshot::SystemViewsRead;
  Start();
  SendCommand(static_cast<int>(CommandId::kTab4));
  const auto shown = [this](services::SystemViewsNote note, std::size_t failures = 0) {
    controllers::ModulesState done = state();
    done.search = SearchState::kDone;
    done.failures.resize(failures);
    done.system_views = std::move(note);
    modules().ShowState(done);
    return StatusText(modules());
  };
  EXPECT_EQ(shown({}), L"");
  EXPECT_EQ(shown({.unnamed = 1}), L"1 of System's mapped files has no name and is not listed");
  EXPECT_EQ(shown({.unnamed = 37}, 1),
            L"1 process could not be read; 37 of System's mapped files have no name and are not "
            L"listed");
  EXPECT_EQ(shown({.read = SystemViewsRead::kIncomplete, .unnamed = 37}),
            L"Some of System's mapped files may be missing");
  EXPECT_EQ(shown({.read = SystemViewsRead::kNoneNamed}),
            L"System's mapped files are not listed: Windows gives no names for them");
  EXPECT_EQ(shown({.read = SystemViewsRead::kFailed, .error = L"mock"}),
            L"System's mapped files could not be read: mock");
}

// A theme set before the page and the pane are made styles them when they are.
TEST_F(ModulesTabTest, AThemeSetBeforeAViewIsMadeStylesIt) {
  Start(settings::ThemeSetting::kDark);
  ASSERT_EQ(modules().hwnd(), nullptr) << "not before its tab is selected";
  ASSERT_EQ(app().window().modules_pane().hwnd(), nullptr) << "not before it is shown";
  SendCommand(static_cast<int>(CommandId::kLowerModules));
  ASSERT_NE(app().window().modules_pane().list(), nullptr);
  SendCommand(static_cast<int>(CommandId::kTab4));
  ASSERT_NE(modules().list(), nullptr);
  const COLORREF field = app().theme().palette().field;
  EXPECT_EQ(ListView_GetBkColor(app().window().modules_pane().list()), field);
  EXPECT_EQ(ListView_GetBkColor(modules().list()), field);
  Settle();
}

// The pane shows the view chosen, for the process selected: this process's modules, then its
// handles, and none of either for a mock process. Only the view shown queries.
TEST_F(ModulesTabTest, TheLowerPaneSwitchesViewsAcrossSelectionChanges) {
  MockProcess other;
  other.key = kMockOnly;
  other.name = L"mockonly.exe";
  StartWith({OwnProcess(), other});
  HandlesPane& handles = app().window().handles_pane();
  ModulesPane& pane = app().window().modules_pane();
  const HMENU menu = GetMenu(app().window().hwnd());
  const auto checked = [menu](CommandId id) {
    return (GetMenuState(menu, static_cast<UINT>(id), MF_BYCOMMAND) & MF_CHECKED) != 0;
  };
  ASSERT_NO_FATAL_FAILURE(SelectProcess(kOwnName));
  ASSERT_TRUE(Pump([&handles] { return handles.row_count() > 0; }));
  EXPECT_EQ(app().process_modules().state().search, SearchState::kIdle) << "not shown";
  EXPECT_TRUE(checked(CommandId::kLowerHandles));

  Press(list(), L'D', true);
  EXPECT_TRUE(checked(CommandId::kLowerModules));
  EXPECT_FALSE(checked(CommandId::kLowerHandles));
  ASSERT_NE(pane.hwnd(), nullptr);
  EXPECT_NE(IsWindowVisible(pane.hwnd()), FALSE);
  EXPECT_EQ(IsWindowVisible(handles.hwnd()), FALSE);
  ASSERT_TRUE(Pump([&pane] { return pane.row_count() > 0; }));
  bool ntdll = false;
  for (int i = 0; std::cmp_less(i, pane.row_count()); ++i) {
    ntdll = ntdll || pane.CellText(i, ModuleColumn::kPath).ends_with(L"ntdll.dll");
  }
  EXPECT_TRUE(ntdll);
  EXPECT_EQ(app().process_modules().busy_count(), 0U) << "the lower pane is never busy";

  ASSERT_NO_FATAL_FAILURE(SelectProcess(other.name));
  ASSERT_TRUE(Pump([this] {
    return app().process_modules().state().process == kMockOnly &&
           app().process_modules().state().search == SearchState::kDone;
  }));
  EXPECT_EQ(pane.row_count(), 0U);
  EXPECT_EQ(app().process_handles().state().search, SearchState::kIdle) << "not shown";

  SendCommand(static_cast<int>(CommandId::kLowerHandles));
  EXPECT_EQ(IsWindowVisible(pane.hwnd()), FALSE);
  EXPECT_NE(IsWindowVisible(handles.hwnd()), FALSE);
  ASSERT_NO_FATAL_FAILURE(SelectProcess(kOwnName));
  ASSERT_TRUE(Pump([&handles] { return handles.row_count() > 0; }));
  SendCommand(static_cast<int>(CommandId::kLowerModules));
  ASSERT_TRUE(Pump([&pane] { return pane.row_count() > 0; }));
  Settle();
}

// Show Modules of the Process menu shows the pane with its Modules view.
TEST_F(ModulesTabTest, ShowModulesShowsTheLowerPane) {
  StartWith({OwnProcess()});
  SendCommand(static_cast<int>(CommandId::kShowLowerPane));
  ASSERT_FALSE(app().processes().state().lower_pane);
  ASSERT_NO_FATAL_FAILURE(ContextMenu(list(), RowOf(kOwnName), {VK_DOWN, VK_DOWN, VK_RETURN}));
  ASSERT_TRUE(Pump([this] { return app().processes().state().lower_pane; }));
  EXPECT_EQ(app().processes().state().lower_view, services::LowerView::kModules);
  const ModulesPane& pane = app().window().modules_pane();
  ASSERT_TRUE(Pump([&pane] { return pane.row_count() > 0; }));
  Settle();
}

}  // namespace
}  // namespace qi::ui::test
