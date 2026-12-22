// The process list across theme switches.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <string>
#include <vector>

#include "gui_fixture.h"
#include "mock_processes.h"
#include "processes_tab_fixture.h"
#include "qi/settings/settings.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/ui/main_window.h"

namespace qi::ui::test {
namespace {

class ListThemeTest : public ProcessesTabTest {
 protected:
  // The pixels 2 and 1 left of the right edge of each column that ends inside the list's client
  // area, in `name`'s row, in subitem order. Expects that to be at least the first kLeastColumns
  // columns, through Network in the default layout, or every column when there are fewer.
  [[nodiscard]] std::vector<COLORREF> EdgePixels(const std::wstring& name) {
    constexpr int kLeastColumns = 8;
    const CapturedWindow captured(list());
    EXPECT_TRUE(captured.ok());
    RECT row{};
    EXPECT_NE(ListView_GetItemRect(list(), RowOf(name), &row, LVIR_BOUNDS), FALSE);
    RECT client{};
    EXPECT_NE(GetClientRect(list(), &client), FALSE);
    std::vector<COLORREF> pixels;
    int checked = 0;
    for (int column = 0; column < page().columns().count(); ++column) {
      RECT title{};
      EXPECT_NE(Header_GetItemRect(ListView_GetHeader(list()), column, &title), FALSE);
      if (row.left + title.right > client.right) {
        continue;  // Past the client area: the capture holds no pixel there.
      }
      ++checked;
      for (const LONG inside : {2L, 1L}) {
        POINT at{.x = row.left + title.right - inside, .y = row.top + 2};
        static_cast<void>(ClientToScreen(list(), &at));
        pixels.push_back(captured.At(at));
      }
    }
    EXPECT_GE(checked, std::min(kLeastColumns, page().columns().count()));
    return pixels;
  }
  // The Process cell's top left pixel: its state icon draws nothing there.
  [[nodiscard]] COLORREF IconCorner(const std::wstring& name) {
    RECT row{};
    RECT title{};
    EXPECT_NE(ListView_GetItemRect(list(), RowOf(name), &row, LVIR_BOUNDS), FALSE);
    EXPECT_NE(Header_GetItemRect(ListView_GetHeader(list()), 0, &title), FALSE);
    POINT at{.x = row.left + title.left, .y = row.top};
    static_cast<void>(ClientToScreen(list(), &at));
    return CapturedWindow(list()).At(at);
  }
  // Every column edge of a filled row is its fill, and of a plain one the list's color; the
  // indent and the icons have no fill.
  void ExpectFilledEdges() {
    const std::wstring filled = L"mockservice.exe";
    const CapturedWindow captured(list());
    ASSERT_TRUE(captured.ok());
    const COLORREF field = app().theme().palette().field;
    const COLORREF fill = Fill(captured, RowOf(filled), ProcessColumn::kPid);
    EXPECT_NE(fill, field);
    const std::vector<COLORREF> edges = EdgePixels(filled);
    EXPECT_EQ(edges, std::vector<COLORREF>(edges.size(), fill));
    EXPECT_EQ(EdgePixels(L"mockplain.exe"), std::vector<COLORREF>(edges.size(), field));
    EXPECT_EQ(IconCorner(filled), field);
  }
  // The row fill starts at the label's middle. A row under the pointer has one color on both sides
  // of it, above the text.
  void ExpectNoSeamInAHotRow() {
    constexpr LONG kBeside = 4;
    const int row = RowOf(L"mockservice.exe");
    static_cast<void>(ListView_SetHotItem(list(), row));
    static_cast<void>(InvalidateRect(list(), nullptr, FALSE));
    const CapturedWindow captured(list());
    ASSERT_TRUE(captured.ok());
    ASSERT_EQ(ListView_GetHotItem(list()), row);
    RECT label{};
    ASSERT_NE(ListView_GetItemRect(list(), row, &label, LVIR_LABEL), FALSE);
    POINT middle{.x = (label.left + label.right) / 2, .y = label.top + 1};
    static_cast<void>(ClientToScreen(list(), &middle));
    EXPECT_EQ(captured.At(POINT{.x = middle.x - kBeside, .y = middle.y}),
              captured.At(POINT{.x = middle.x + kBeside, .y = middle.y}));
    static_cast<void>(ListView_SetHotItem(list(), -1));
  }
};

TEST_F(ListThemeTest, ALightFillReachesTheColumnEdgesAlsoAfterDark) {
  StartWithEveryHighlight(OnePerCategory());
  Quiesce();
  ASSERT_NO_FATAL_FAILURE(ExpectFilledEdges());
  ASSERT_NO_FATAL_FAILURE(SwitchTheme(true));
  ASSERT_NO_FATAL_FAILURE(SwitchTheme(false));
  ASSERT_NO_FATAL_FAILURE(ExpectFilledEdges());
  ASSERT_NO_FATAL_FAILURE(ExpectNoSeamInAHotRow());
  // With a column before the Process column.
  constexpr std::array<snapshot::ShownColumn, 3> kPidFirst{
      {{.column = ProcessColumn::kPid, .width = 60},
       {.column = ProcessColumn::kName, .width = 200},
       {.column = ProcessColumn::kUser, .width = 150}}};
  app().processes().SetColumns(snapshot::ColumnLayout(kPidFirst));
  Quiesce();
  ASSERT_NO_FATAL_FAILURE(ExpectFilledEdges());
}

// The dark theme's column lines show on filled rows, the same after Light.
TEST_F(ListThemeTest, DarkColumnLinesStayOnFilledRows) {
  StartWithEveryHighlight(OnePerCategory(), settings::ThemeSetting::kDark);
  Quiesce();
  ASSERT_TRUE(app().theme().dark());
  const std::vector<COLORREF> start = EdgePixels(L"mockservice.exe");
  const std::vector<COLORREF> plain = EdgePixels(L"mockplain.exe");
  EXPECT_EQ(start, plain) << "the lines, not the fill";
  ASSERT_FALSE(plain.empty());
  EXPECT_NE(plain.front(), app().theme().palette().field);
  ASSERT_NO_FATAL_FAILURE(SwitchTheme(false));
  ASSERT_NO_FATAL_FAILURE(SwitchTheme(true));
  EXPECT_EQ(EdgePixels(L"mockservice.exe"), start);
}

}  // namespace
}  // namespace qi::ui::test
