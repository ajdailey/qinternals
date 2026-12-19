// The Processes tab's highlights, heatmap, columns, column sets, update interval and status-bar
// figures, over the real services and mock processes.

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
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "gui_fixture.h"
#include "mock_processes.h"
#include "processes_tab_fixture.h"
#include "qi/common/process_key.h"
#include "qi/controllers/processes_controller.h"
#include "qi/settings/settings.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/highlight.h"
#include "qi/ui/column_dialogs.h"
#include "qi/ui/highlight_dialog.h"
#include "qi/ui/main_window.h"
#include "qi/ui/row_colors.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui::test {
namespace {

using snapshot::HighlightCategory;

constexpr std::uint32_t kJoinedPid = 5000;
constexpr std::size_t kTextLength = 64;
constexpr std::size_t kReasonLength = 256;
constexpr int kListId = 400;  // column_dialogs.cpp.
constexpr int kRenameId = 402;
constexpr int kDeleteId = 403;

class ProcessesChoicesTest : public ProcessesTabTest {
 protected:
  // Whether the state icon left of the row's program icon drew anything over the row's fill.
  [[nodiscard]] bool HasStateIcon(const CapturedWindow& captured, int row) {
    RECT icon{.left = LVIR_ICON, .top = 0, .right = 0, .bottom = 0};
    static_cast<void>(SendMessageW(list(), LVM_GETITEMRECT, static_cast<WPARAM>(row),
                                   std::bit_cast<LPARAM>(&icon)));
    const int side = app().window().icons()->side();
    const COLORREF fill = Fill(captured, row, ProcessColumn::kPid);
    for (int y = icon.top; y < icon.bottom; ++y) {
      for (int x = std::max<int>(icon.left - side, 0); x < icon.left; ++x) {
        POINT at{.x = x, .y = y};
        static_cast<void>(ClientToScreen(list(), &at));
        if (captured.At(at) != fill) {
          return true;
        }
      }
    }
    return false;
  }
  // Pumps until the background checks have marked mockdotnet.exe and mockpacked.exe; false past the
  // bound.
  [[nodiscard]] bool WaitForChecks() {
    return Pump([this] {
      const auto marked = [this](const wchar_t* name, HighlightCategory category) {
        const int row = RowOf(name);
        return row >= 0 &&
               page().rows()->rows.at(static_cast<std::size_t>(row)).highlight == category;
      };
      return marked(L"mockdotnet.exe", HighlightCategory::kDotNet) &&
             marked(L"mockpacked.exe", HighlightCategory::kPacked);
    });
  }
  void ExpectFills(bool dark) {
    const CapturedWindow captured(list());
    ASSERT_TRUE(captured.ok());
    const snapshot::HighlightPalette palette = app().processes().state().highlights;
    const std::array<std::pair<const wchar_t*, HighlightCategory>, 8> rows{
        {{L"mocksuspended.exe", HighlightCategory::kSuspended},
         {L"mockprotected.exe", HighlightCategory::kProtected},
         {L"mockpacked.exe", HighlightCategory::kPacked},
         {L"mockpackaged.exe", HighlightCategory::kPackaged},
         {L"mockjob.exe", HighlightCategory::kJob},
         {L"mockservice.exe", HighlightCategory::kService},
         {L"mockdotnet.exe", HighlightCategory::kDotNet},
         {L"mockown.exe", HighlightCategory::kOwn}}};
    for (const auto& [name, category] : rows) {
      const int row = RowOf(name);
      EXPECT_EQ(Fill(captured, row, ProcessColumn::kPid), ToColorRef(palette.color(category, dark)))
          << name << (dark ? L" dark" : L" light");
      EXPECT_TRUE(HasStateIcon(captured, row)) << name;
    }
    const int plain = RowOf(L"mockplain.exe");
    EXPECT_EQ(Fill(captured, plain, ProcessColumn::kPid), app().theme().palette().field);
    EXPECT_FALSE(HasStateIcon(captured, plain));
  }
};

TEST_F(ProcessesChoicesTest, HighlightFillsAndStateIconsFollowTheTheme) {
  PackTheMock();
  StartWithEveryHighlight(OnePerCategory());
  ASSERT_TRUE(WaitForChecks());
  ASSERT_NO_FATAL_FAILURE(ExpectFills(false));
  Command(static_cast<int>(CommandId::kThemeDark));
  ASSERT_TRUE(Pump([this] { return app().theme().dark(); }));
  Settle();
  ASSERT_NO_FATAL_FAILURE(ExpectFills(true));
}

// A process that joins is new and one that leaves stays, exiting, until the next snapshot.
TEST_F(ProcessesChoicesTest, NewAndExitingRowsAreMarkedForOneUpdate) {
  StartWithEveryHighlight(OnePerCategory());
  std::vector<MockProcess> next = OnePerCategory();
  next.back().key = {.pid = kJoinedPid, .create_time = kJoinedPid};
  next.back().name = L"mockjoined.exe";
  processes().Set(next);
  TakeSnapshot();
  const snapshot::HighlightPalette palette;
  {
    const CapturedWindow captured(list());
    ASSERT_TRUE(captured.ok());
    ASSERT_GE(RowOf(L"mockplain.exe"), 0) << "the exited row stays";
    EXPECT_EQ(Fill(captured, RowOf(L"mockplain.exe"), ProcessColumn::kPid),
              ToColorRef(palette.color(HighlightCategory::kExiting, false)));
    EXPECT_EQ(Fill(captured, RowOf(L"mockjoined.exe"), ProcessColumn::kPid),
              ToColorRef(palette.color(HighlightCategory::kNew, false)));
  }
  TakeSnapshot();
  EXPECT_EQ(RowOf(L"mockplain.exe"), -1);
  const CapturedWindow captured(list());
  ASSERT_TRUE(captured.ok());
  EXPECT_EQ(Fill(captured, RowOf(L"mockjoined.exe"), ProcessColumn::kPid),
            app().theme().palette().field);
}

TEST_F(ProcessesChoicesTest, HighlightColorsDialogRepaintsTheRows) {
  constexpr snapshot::Rgb kChosen = 0x40C0FF;
  // The dialog lists the categories in precedence order.
  const int kJobRow =
      static_cast<int>(std::ranges::find(snapshot::kHighlightCategories, HighlightCategory::kJob) -
                       snapshot::kHighlightCategories.begin());
  StartWithEveryHighlight(OnePerCategory());
  const snapshot::HighlightPalette before = app().processes().state().highlights;
  const auto change = [this](int closing) {
    ASSERT_NO_FATAL_FAILURE(Open(CommandId::kHighlightColors));
    auto& dialog = dynamic_cast<HighlightColorsDialog&>(*app().window().processes_dialog());
    ListView_SetItemState(dialog.list(), kJobRow, LVIS_SELECTED, LVIS_SELECTED);
    const int calls = colors().calls();
    Click(dialog, HighlightColorsDialog::kChangeId);
    ASSERT_TRUE(Pump([this, calls] { return colors().calls() > calls; }));
    Click(dialog, closing);
    ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));
  };
  colors().set_answer(kChosen);
  ASSERT_NO_FATAL_FAILURE(change(IDCANCEL));
  EXPECT_EQ(colors().initial(), before.color(HighlightCategory::kJob, false));
  EXPECT_EQ(app().processes().state().highlights, before) << "Cancel changes nothing";

  ASSERT_NO_FATAL_FAILURE(change(IDOK));
  ASSERT_TRUE(Arranged([] { return true; }));
  const snapshot::HighlightPalette after = app().processes().state().highlights;
  EXPECT_EQ(after.color(HighlightCategory::kJob, false), kChosen);
  EXPECT_EQ(after.color(HighlightCategory::kJob, true), before.color(HighlightCategory::kJob, true))
      << "the other theme's color stays";
  {
    const CapturedWindow captured(list());
    ASSERT_TRUE(captured.ok());
    EXPECT_EQ(Fill(captured, RowOf(L"mockjob.exe"), ProcessColumn::kPid), ToColorRef(kChosen));
  }

  // Unchecked, the category marks no row.
  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kHighlightColors));
  auto& dialog = dynamic_cast<HighlightColorsDialog&>(*app().window().processes_dialog());
  ListView_SetCheckState(dialog.list(), kJobRow, FALSE);
  Click(dialog, IDOK);
  ASSERT_TRUE(Arranged([this] { return app().window().processes_dialog() == nullptr; }));
  const CapturedWindow captured(list());
  ASSERT_TRUE(captured.ok());
  EXPECT_EQ(Fill(captured, RowOf(L"mockjob.exe"), ProcessColumn::kPid),
            app().theme().palette().field);
}

// The busiest cell takes a shade, off and on again, in each theme; a cell without a value none.
TEST_F(ProcessesChoicesTest, HeatmapShadingToggles) {
  constexpr double kBusy = 80;
  constexpr std::uint64_t kRate = 1024;
  std::vector<MockProcess> processes = OnePerCategory();
  processes.back().cpu_percent = kBusy;
  processes.back().io_per_second = kRate;
  StartWith(processes);
  const int row = RowOf(L"mockplain.exe");
  for (const bool dark : {false, true}) {
    if (dark) {
      Command(static_cast<int>(CommandId::kThemeDark));
      ASSERT_TRUE(Pump([this] { return app().theme().dark(); }));
      Settle();
    }
    const COLORREF field = app().theme().palette().field;
    for (const bool on : {true, false}) {
      SendCommand(static_cast<int>(CommandId::kHeatmap));
      ASSERT_TRUE(Arranged([this, on] { return app().processes().state().heatmap == on; }));
      const CapturedWindow captured(list());
      ASSERT_TRUE(captured.ok());
      EXPECT_EQ(Fill(captured, row, ProcessColumn::kCpu) != field, on) << dark;
      EXPECT_EQ(Fill(captured, row, ProcessColumn::kIo) == app().theme().palette().heat, on)
          << "the largest rate: the top of the scale";
      EXPECT_EQ(Fill(captured, row, ProcessColumn::kPid), field);
      EXPECT_EQ(Fill(captured, RowOf(L"mockjob.exe"), ProcessColumn::kCpu),
                Fill(captured, RowOf(L"mockjob.exe"), ProcessColumn::kPid))
          << "no load: the row's fill stays";
    }
  }
}

TEST_F(ProcessesChoicesTest, TheColumnsDialogShowsAndHidesColumns) {
  StartWith(OnePerCategory());
  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kColumns));
  auto& dialog = dynamic_cast<ColumnsDialog&>(*app().window().processes_dialog());
  EXPECT_EQ(ListView_GetItemCount(dialog.list()), static_cast<int>(snapshot::kProcessColumnCount));
  ListView_SetCheckState(dialog.list(), static_cast<int>(ProcessColumn::kName), FALSE);
  EXPECT_NE(ListView_GetCheckState(dialog.list(), static_cast<int>(ProcessColumn::kName)), FALSE)
      << "the Process column stays";
  ListView_SetCheckState(dialog.list(), static_cast<int>(ProcessColumn::kUser), FALSE);
  ListView_SetCheckState(dialog.list(), static_cast<int>(ProcessColumn::kServices), TRUE);
  ListView_SetCheckState(dialog.list(), static_cast<int>(ProcessColumn::kProtection), TRUE);
  Click(dialog, IDOK);
  ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));
  EXPECT_EQ(page().columns().IndexOf(ProcessColumn::kUser), -1);
  EXPECT_EQ(Header_GetItemCount(ListView_GetHeader(list())),
            static_cast<int>(snapshot::kDefaultColumnCount) + 1);
  TakeSnapshot();
  EXPECT_EQ(Cell(RowOf(L"mockservice.exe"), ProcessColumn::kServices), L"mocksvc");
  EXPECT_EQ(Cell(RowOf(L"mockprotected.exe"), ProcessColumn::kProtection), L"Antimalware-Light");
  EXPECT_EQ(Cell(RowOf(L"mockplain.exe"), ProcessColumn::kServices), L"");
}

// A header drag and a width change, as the header reports their end, go to the saved layout.
TEST_F(ProcessesChoicesTest, AHeaderDragAndAWidthAreKept) {
  constexpr int kWidth = 133;
  StartWith(OnePerCategory());
  const int dpi = static_cast<int>(GetDpiForWindow(list()));
  std::vector<int> order(static_cast<std::size_t>(page().columns().count()));
  ASSERT_NE(ListView_GetColumnOrderArray(list(), page().columns().count(), order.data()), FALSE);
  std::ranges::reverse(order);
  static_cast<void>(ListView_SetColumnOrderArray(list(), page().columns().count(), order.data()));
  static_cast<void>(
      ListView_SetColumnWidth(list(), 1, MulDiv(kWidth, dpi, USER_DEFAULT_SCREEN_DPI)));
  NMHEADERW done{};
  done.hdr = {
      .hwndFrom = ListView_GetHeader(list()), .idFrom = 0, .code = static_cast<UINT>(HDN_ENDDRAG)};
  static_cast<void>(SendMessageW(page().hwnd(), WM_NOTIFY, 0, std::bit_cast<LPARAM>(&done)));
  // Reversed: the default layout's last column comes first.
  const ProcessColumn last = snapshot::ColumnLayout().columns().back().column;
  ASSERT_TRUE(Pump(
      [this, last] { return app().processes().state().columns.columns().front().column == last; }));
  const snapshot::ColumnLayout layout = app().processes().state().columns;
  EXPECT_EQ(layout.columns().back().column, ProcessColumn::kName);
  const auto pid =
      std::ranges::find(layout.columns(), ProcessColumn::kPid, &snapshot::ShownColumn::column);
  ASSERT_NE(pid, layout.columns().end());
  EXPECT_NEAR(pid->width, kWidth, 1) << "at 96 DPI";
  EXPECT_EQ(Cell(RowOf(L"mockjob.exe"), ProcessColumn::kPid), std::to_wstring(kCategoryPid + 12))
      << "the cells follow their columns";
}

// A column dragged to nothing comes back at the narrowest width, also when the layout saved for it
// is that one already.
TEST_F(ProcessesChoicesTest, AColumnDraggedShutKeepsTheNarrowestWidth) {
  StartWith(OnePerCategory());
  const int dpi = static_cast<int>(GetDpiForWindow(list()));
  const int narrowest = MulDiv(snapshot::kNarrowestColumn, dpi, USER_DEFAULT_SCREEN_DPI);
  for (int drag = 0; drag < 2; ++drag) {
    static_cast<void>(ListView_SetColumnWidth(list(), 1, 0));
    ASSERT_EQ(ListView_GetColumnWidth(list(), 1), 0);
    NMHEADERW done{};
    done.hdr = {.hwndFrom = ListView_GetHeader(list()),
                .idFrom = 0,
                .code = static_cast<UINT>(HDN_ENDTRACKW)};
    static_cast<void>(SendMessageW(page().hwnd(), WM_NOTIFY, 0, std::bit_cast<LPARAM>(&done)));
    ASSERT_TRUE(Pump([this, narrowest] { return ListView_GetColumnWidth(list(), 1) == narrowest; }))
        << "drag " << drag;
    const snapshot::ColumnLayout layout = app().processes().state().columns;
    const auto pid =
        std::ranges::find(layout.columns(), ProcessColumn::kPid, &snapshot::ShownColumn::column);
    ASSERT_NE(pid, layout.columns().end());
    EXPECT_EQ(pid->width, snapshot::kNarrowestColumn);
  }
}

TEST_F(ProcessesChoicesTest, ColumnSetsAreSavedLoadedAndOrganized) {
  StartWith(OnePerCategory());
  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kSaveColumnSet));
  {
    auto& save = dynamic_cast<SaveColumnSetDialog&>(*app().window().processes_dialog());
    EXPECT_EQ(IsWindowEnabled(GetDlgItem(save.hwnd(), IDOK)), FALSE) << "no name yet";
    static_cast<void>(SetWindowTextW(save.name(), L"mock & all"));
    EXPECT_NE(IsWindowEnabled(GetDlgItem(save.hwnd(), IDOK)), FALSE);
    Click(save, IDOK);
  }
  ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));
  app().processes().SetColumns(snapshot::ColumnLayout().WithShown({}));
  EXPECT_EQ(page().columns().count(), 1);
  const UINT set = static_cast<UINT>(CommandId::kColumnSet1);
  std::array<wchar_t, kTextLength> text{};
  EXPECT_GT(GetMenuStringW(GetMenu(app().window().hwnd()), set, text.data(),
                           static_cast<int>(text.size()), MF_BYCOMMAND),
            0);
  EXPECT_STREQ(text.data(), L"mock && all");
  SendCommand(static_cast<int>(set));
  EXPECT_EQ(page().columns().count(), static_cast<int>(snapshot::kDefaultColumnCount));

  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kOrganizeColumnSets));
  auto& sets = dynamic_cast<ColumnSetsDialog&>(*app().window().processes_dialog());
  EXPECT_EQ(ListView_GetItemCount(GetDlgItem(sets.hwnd(), kListId)), 1);
  static_cast<void>(SetWindowTextW(sets.name(), L"renamed"));
  Click(sets, kRenameId);
  ASSERT_EQ(app().processes().state().column_sets.size(), 1U);
  EXPECT_EQ(app().processes().state().column_sets.front().name, L"renamed");
  Click(sets, kDeleteId);
  EXPECT_TRUE(app().processes().state().column_sets.empty());
  EXPECT_EQ(ListView_GetItemCount(sets.list()), 0);
  EXPECT_EQ(IsWindowEnabled(GetDlgItem(sets.hwnd(), kDeleteId)), FALSE);
  Click(sets, IDOK);
  ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));
  EXPECT_EQ(GetMenuState(GetMenu(app().window().hwnd()), set, MF_BYCOMMAND), static_cast<UINT>(-1));
}

// A refused save or rename says why in its dialog, which stays; another name clears it. Enter in
// the Organize dialog's name box renames, and only Close closes it.
TEST_F(ProcessesChoicesTest, ARefusedColumnSetChangeShowsWhy) {
  StartWith(OnePerCategory());
  for (std::size_t i = 0; i < snapshot::kMostColumnSets; ++i) {
    EXPECT_EQ(app().processes().SaveColumnSet(std::format(L"mock {}", i)),
              snapshot::ColumnSetRefusal::kNone);
  }
  const auto text = [](HWND control) {
    std::array<wchar_t, kReasonLength> read{};
    static_cast<void>(GetWindowTextW(control, read.data(), static_cast<int>(read.size())));
    return std::wstring(read.data());
  };
  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kSaveColumnSet));
  {
    auto& save = dynamic_cast<SaveColumnSetDialog&>(*app().window().processes_dialog());
    static_cast<void>(SetWindowTextW(save.name(), L"one more"));
    Click(save, IDOK);
    EXPECT_NE(save.hwnd(), nullptr) << "the dialog stays";
    EXPECT_EQ(text(save.reason()), Format(IDS_SET_TOO_MANY, snapshot::kMostColumnSets));
    static_cast<void>(SetWindowTextW(save.name(), L"mock 3"));
    EXPECT_EQ(text(save.reason()), L"");
    Click(save, IDOK);
  }
  ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));

  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kOrganizeColumnSets));
  auto& sets = dynamic_cast<ColumnSetsDialog&>(*app().window().processes_dialog());
  static_cast<void>(SetFocus(sets.name()));
  const auto enter = [this, &sets](const wchar_t* name) {
    static_cast<void>(SetWindowTextW(sets.name(), name));
    Press(sets.name(), VK_RETURN, false);
    ASSERT_NE(sets.hwnd(), nullptr) << "Enter does not close the dialog";
  };
  ASSERT_NO_FATAL_FAILURE(enter(L"MOCK 1"));
  EXPECT_EQ(app().processes().state().column_sets.front().name, L"mock 0");
  EXPECT_EQ(text(sets.reason()), Text(IDS_SET_NAME_TAKEN));
  ASSERT_NO_FATAL_FAILURE(enter(L"renamed"));
  EXPECT_EQ(app().processes().state().column_sets.front().name, L"renamed");
  EXPECT_EQ(text(sets.reason()), L"");
  ASSERT_NO_FATAL_FAILURE(enter(L"")) << "nothing to rename to";
  static_cast<void>(SetFocus(sets.name()));
  static_cast<void>(SendMessageW(GetDlgItem(sets.hwnd(), IDOK), BM_CLICK, 0, 0));
  ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));
}

// A dimmed row's text over every default fill and every shade of the heatmap, per theme.
TEST(RowColorsTest, DimmedTextMeetsTextContrast) {
  constexpr std::array<float, 6> kFractions{0, 0.01F, 0.1F, 0.3F, 0.6F, 1};
  std::vector<HighlightCategory> categories{HighlightCategory::kNone};
  categories.insert(categories.end(), snapshot::kHighlightCategories.begin(),
                    snapshot::kHighlightCategories.end());
  const auto contrast = [](const CellColors& colors) {
    return snapshot::Contrast(ToRgb(colors.text), ToRgb(colors.fill));
  };
  for (const bool dark : {false, true}) {
    const Palette palette = PaletteFor(dark);
    for (const HighlightCategory category : categories) {
      snapshot::ArrangedRow row;
      row.dimmed = true;
      row.highlight = category;
      const CellColors colors = RowColors(row, palette, snapshot::HighlightPalette());
      EXPECT_GE(contrast(colors), snapshot::kTextContrast) << static_cast<int>(category) << dark;
      for (const float fraction : kFractions) {
        row.heat.cpu = fraction;
        EXPECT_GE(contrast(ShadedColors(row, ProcessColumn::kCpu, palette, colors)),
                  snapshot::kTextContrast)
            << fraction << dark;
      }
    }
  }
}

TEST_F(ProcessesChoicesTest, TheIntervalMenuRestartsTheTimer) {
  StartWith(OnePerCategory());
  const HMENU menu = GetMenu(app().window().hwnd());
  const auto checked = [menu](CommandId id) {
    return (GetMenuState(menu, static_cast<UINT>(id), MF_BYCOMMAND) & MF_CHECKED) != 0;
  };
  EXPECT_TRUE(checked(CommandId::kInterval2)) << "1 second by default";
  const std::uint64_t takes = processes().takes();
  SendCommand(static_cast<int>(CommandId::kInterval1));
  EXPECT_TRUE(checked(CommandId::kInterval1));
  EXPECT_FALSE(checked(CommandId::kInterval2));
  ASSERT_TRUE(Pump([this, takes] { return processes().takes() > takes; })) << "the timer runs";
}

TEST_F(ProcessesChoicesTest, TheStatusBarShowsCpuAndCommit) {
  Start();
  const auto shown = [this] {
    std::array<wchar_t, kTextLength> text{};
    static_cast<void>(
        GetWindowTextW(app().window().counters(), text.data(), static_cast<int>(text.size())));
    return std::wstring(text.data());
  };
  EXPECT_EQ(shown(), L"CPU  Commit") << "unknown until a snapshot";
  TakeSnapshot();
  TakeSnapshot();
  ASSERT_TRUE(Pump([&shown] {
    const std::wstring text = shown();
    return text.contains(L"  Commit ") && text.ends_with(L"%");
  })) << shown();
}

// The reason of a failed figure is the part's tooltip, made for the first one.
TEST_F(ProcessesChoicesTest, AFailedFigureHasItsReasonAsTooltip) {
  Start();
  EXPECT_EQ(app().window().counters_tip(), nullptr);
  controllers::ProcessesState state = app().processes().state();
  state.commit = {.percent = std::nullopt, .error = L"mock commit error"};
  page().ShowState(state);
  const HWND tip = app().window().counters_tip();
  ASSERT_NE(tip, nullptr);
  const auto shown = [this, tip] {
    std::array<wchar_t, kReasonLength> text{};
    TTTOOLINFOW tool{};
    tool.cbSize = sizeof(TTTOOLINFOW);
    tool.hwnd = app().window().hwnd();
    tool.uId = std::bit_cast<UINT_PTR>(app().window().counters());
    tool.lpszText = text.data();
    static_cast<void>(SendMessageW(tip, TTM_GETTEXTW, kReasonLength, std::bit_cast<LPARAM>(&tool)));
    return std::wstring(text.data());
  };
  EXPECT_TRUE(shown().contains(L"mock commit error")) << shown();
  state.commit.error.clear();
  page().ShowState(state);
  EXPECT_EQ(shown(), L"");
  EXPECT_EQ(app().window().counters_tip(), tip);
}

}  // namespace
}  // namespace qi::ui::test
