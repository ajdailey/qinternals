// The Highlight Colors dialog's rows, and the keyboard in it and in the Columns dialog.

#include "qi/ui/highlight_dialog.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "gui_fixture.h"
#include "mock_processes.h"
#include "processes_tab_fixture.h"
#include "qi/snapshot/highlight.h"
#include "qi/ui/column_dialogs.h"
#include "qi/ui/main_window.h"
#include "qi/ui/row_colors.h"

namespace qi::ui::test {
namespace {

constexpr std::size_t kTextLength = 64;

enum class Part : std::uint8_t { kLabel, kSample };  // A row's two columns.

class HighlightDialogTest : public ProcessesTabTest {
 protected:
  [[nodiscard]] static std::wstring ItemText(HWND choices, int row, Part part) {
    std::array<wchar_t, kTextLength> text{};
    ListView_GetItemText(choices, row, static_cast<int>(part), text.data(),
                         static_cast<int>(text.size()));
    return text.data();
  }
  // The pixel at mid height of a cell, 8 pixels left of its right edge: past its text.
  [[nodiscard]] static COLORREF Pixel(const CapturedWindow& captured, HWND choices, int row,
                                      Part part) {
    constexpr int kInside = 8;
    RECT cell{.left = LVIR_LABEL, .top = static_cast<int>(part), .right = 0, .bottom = 0};
    EXPECT_NE(SendMessageW(choices, part == Part::kLabel ? LVM_GETITEMRECT : LVM_GETSUBITEMRECT,
                           static_cast<WPARAM>(row), std::bit_cast<LPARAM>(&cell)),
              FALSE);
    POINT at{.x = cell.right - kInside, .y = (cell.top + cell.bottom) / 2};
    static_cast<void>(ClientToScreen(choices, &at));
    return captured.At(at);
  }
  void CloseDialog() {
    Click(*app().window().processes_dialog(), IDCANCEL);
    ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));
  }
};

TEST_F(HighlightDialogTest, EachCategoryHasALabelAndASample) {
  StartWith(OnePerCategory());
  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kHighlightColors));
  const HWND choices =
      dynamic_cast<HighlightColorsDialog&>(*app().window().processes_dialog()).list();
  std::vector<std::wstring> labels;
  for (int row = 0; row < ListView_GetItemCount(choices); ++row) {
    labels.push_back(ItemText(choices, row, Part::kLabel));
    EXPECT_EQ(ItemText(choices, row, Part::kSample), L"Sample");
  }
  EXPECT_EQ(labels, (std::vector<std::wstring>{L"Exiting", L"New", L"Suspended", L"Protected",
                                               L"May be packed", L"Packaged", L"In a job",
                                               L"Service", L".NET", L"Own"}));
}

// Every sample has its category's color, also in the selected row and the row under the pointer;
// the selected row's label shows the selection.
TEST_F(HighlightDialogTest, ASampleKeepsItsColorInASelectedAndAHotRow) {
  StartWith(OnePerCategory());
  const snapshot::HighlightPalette palette = app().processes().state().highlights;
  for (const bool dark : {false, true}) {
    if (dark) {
      ASSERT_NO_FATAL_FAILURE(SwitchTheme(true));
    }
    ASSERT_NO_FATAL_FAILURE(Open(CommandId::kHighlightColors));
    const HWND choices =
        dynamic_cast<HighlightColorsDialog&>(*app().window().processes_dialog()).list();
    const int count = ListView_GetItemCount(choices);
    for (int chosen = 0; chosen < count; ++chosen) {
      const int hot = (chosen + 1) % count;
      const int neither = (chosen + 2) % count;
      ListView_SetItemState(choices, chosen, LVIS_SELECTED | LVIS_FOCUSED,
                            LVIS_SELECTED | LVIS_FOCUSED);
      static_cast<void>(ListView_SetHotItem(choices, hot));
      static_cast<void>(InvalidateRect(choices, nullptr, FALSE));
      const CapturedWindow captured(choices);
      ASSERT_TRUE(captured.ok());
      for (int row = 0;
           const snapshot::HighlightCategory category : snapshot::kHighlightCategories) {
        EXPECT_EQ(Pixel(captured, choices, row, Part::kSample),
                  ToColorRef(palette.color(category, dark)))
            << "row " << row << ", selected " << chosen << ", hot " << hot << ", dark " << dark;
        ++row;
      }
      EXPECT_EQ(Pixel(captured, choices, neither, Part::kLabel), app().theme().palette().field)
          << dark;
      EXPECT_NE(Pixel(captured, choices, chosen, Part::kLabel), app().theme().palette().field)
          << dark;
    }
    ASSERT_NO_FATAL_FAILURE(CloseDialog());
  }
}

// Each dialog opens with the keyboard on its list, where the arrow keys move and Space checks, and
// has it there again after another window was active.
TEST_F(HighlightDialogTest, TheKeyboardIsOnTheListWhenItOpensAndWhenItIsActivated) {
  StartWith(OnePerCategory());
  for (const CommandId command : {CommandId::kHighlightColors, CommandId::kColumns}) {
    ASSERT_NO_FATAL_FAILURE(Open(command));
    Dialog& dialog = *app().window().processes_dialog();
    const HWND choices = command == CommandId::kColumns
                             ? dynamic_cast<ColumnsDialog&>(dialog).list()
                             : dynamic_cast<HighlightColorsDialog&>(dialog).list();
    ASSERT_EQ(GetFocus(), choices);
    Press(choices, VK_DOWN, false);
    EXPECT_EQ(ListView_GetNextItem(choices, -1, LVNI_SELECTED), 1);
    const auto checked = [choices] { return ListView_GetCheckState(choices, 1) != FALSE; };
    const bool before = checked();
    Press(choices, VK_SPACE, false);
    EXPECT_TRUE(Pump([&checked, before] { return checked() != before; }));

    static_cast<void>(SendMessageW(dialog.hwnd(), WM_ACTIVATE, WA_INACTIVE, 0));
    static_cast<void>(SetFocus(dialog.hwnd()));
    static_cast<void>(SendMessageW(dialog.hwnd(), WM_ACTIVATE, WA_ACTIVE, 0));
    EXPECT_EQ(GetFocus(), choices);
    ASSERT_NO_FATAL_FAILURE(CloseDialog());
  }
}

}  // namespace
}  // namespace qi::ui::test
