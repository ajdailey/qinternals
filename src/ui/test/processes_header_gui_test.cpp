// The Processes tab's header totals: each column's total in its header (the mock disk at 50%, the
// mock adapter's traffic), none on a hidden column and plain titles in the Columns dialog, the
// totals frozen while paused, the default widths fitting the widest totals, and Light, Dark and
// theme switches with the GDI and USER counts flat (the fixture's stall check fails a UI task
// over 100 ms). The header items' UI Automation names are in uia_names_test.cpp.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstddef>
#include <format>
#include <string>
#include <vector>

#include "gdi_settle.h"
#include "mock_processes.h"
#include "processes_tab_fixture.h"
#include "qi/snapshot/column_layout.h"
#include "qi/ui/column_dialogs.h"
#include "qi/ui/main_window.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui::test {
namespace {

constexpr std::size_t kTextLength = 256;
constexpr int kThemeSwitches = 5;

class ProcessesHeaderTest : public ProcessesTabTest {
 protected:
  // The header text of `column`; empty when it is not shown.
  [[nodiscard]] std::wstring HeaderText(ProcessColumn column) {
    const int index = page().columns().IndexOf(column);
    if (index < 0) {
      return {};
    }
    std::array<wchar_t, kTextLength> text{};
    HDITEMW item{};
    item.mask = HDI_TEXT;
    item.pszText = text.data();
    item.cchTextMax = static_cast<int>(text.size());
    static_cast<void>(Header_GetItem(ListView_GetHeader(list()), index, &item));
    return text.data();
  }
  // Every header text, in subitem order.
  [[nodiscard]] std::vector<std::wstring> HeaderTexts() {
    std::vector<std::wstring> texts;
    texts.reserve(static_cast<std::size_t>(page().columns().count()));
    for (int i = 0; i < page().columns().count(); ++i) {
      texts.push_back(HeaderText(page().columns().At(i).value_or(ProcessColumn::kName)));
    }
    return texts;
  }
  // Takes snapshots until the I/O header reads `text`.
  [[nodiscard]] bool DiskHeaderReads(const std::wstring& text) {
    return Pump([this, &text] {
      if (HeaderText(ProcessColumn::kIo) == text) {
        return true;
      }
      TakeSnapshot();
      return false;
    });
  }
  // Whether `text` in the header's font fits the width of `column`'s header item, with the
  // header's text margins.
  [[nodiscard]] bool Fits(ProcessColumn column, const std::wstring& text) {
    const HWND header = ListView_GetHeader(list());
    RECT item{};
    if (Header_GetItemRect(header, page().columns().IndexOf(column), &item) == FALSE) {
      return false;
    }
    const HDC dc = GetDC(header);
    const auto font = std::bit_cast<HFONT>(SendMessageW(header, WM_GETFONT, 0, 0));
    const HGDIOBJ old = SelectObject(dc, font);
    SIZE size{};
    static_cast<void>(
        GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size));
    static_cast<void>(SelectObject(dc, old));
    static_cast<void>(ReleaseDC(header, dc));
    const int margins = 2 * Header_GetBitmapMargin(header);
    return size.cx + margins <= item.right - item.left;
  }
};

[[nodiscard]] bool StartsAndEnds(const std::wstring& text, const std::wstring& start,
                                 const std::wstring& end) {
  return text.size() > start.size() + end.size() && text.starts_with(start) && text.ends_with(end);
}

TEST_F(ProcessesHeaderTest, EachColumnShowsItsTotal) {
  StartWith(OnePerCategory());
  ASSERT_TRUE(DiskHeaderReads(L"I/O - Disk 50%"));
  EXPECT_TRUE(StartsAndEnds(HeaderText(ProcessColumn::kCpu), L"CPU ", L"%"))
      << HeaderText(ProcessColumn::kCpu);
  EXPECT_TRUE(StartsAndEnds(HeaderText(ProcessColumn::kMemoryPercent), L"Memory ", L"%"))
      << HeaderText(ProcessColumn::kMemoryPercent);
  EXPECT_TRUE(StartsAndEnds(HeaderText(ProcessColumn::kNetwork), L"Network ", L" Mbps"))
      << HeaderText(ProcessColumn::kNetwork);
  EXPECT_EQ(HeaderText(ProcessColumn::kPid), Text(IDS_COLUMN_PID)) << "no total";
}

TEST_F(ProcessesHeaderTest, AHiddenColumnHasNoTotalAndTheDialogKeepsTheTitles) {
  StartWith(OnePerCategory());
  ASSERT_TRUE(DiskHeaderReads(L"I/O - Disk 50%"));
  const snapshot::ColumnLayout& shown = app().processes().state().columns;
  std::vector<ProcessColumn> kept;
  for (const snapshot::ShownColumn& column : shown.columns()) {
    if (column.column != ProcessColumn::kIo) {
      kept.push_back(column.column);
    }
  }
  app().processes().SetColumns(shown.WithShown(kept));
  ASSERT_TRUE(Pump([this] { return page().columns().IndexOf(ProcessColumn::kIo) < 0; }));
  TakeSnapshot();
  for (const std::wstring& text : HeaderTexts()) {
    EXPECT_EQ(text.find(L"Disk"), std::wstring::npos) << text;
  }

  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kColumns));
  auto& dialog = dynamic_cast<ColumnsDialog&>(*app().window().processes_dialog());
  for (const ProcessColumn column : {ProcessColumn::kCpu, ProcessColumn::kIo,
                                     ProcessColumn::kMemoryPercent, ProcessColumn::kNetwork}) {
    std::wstring text(kTextLength, L'\0');
    ListView_GetItemText(dialog.list(), static_cast<int>(column), 0, text.data(),
                         static_cast<int>(text.size()));
    EXPECT_EQ(std::wstring(text.c_str()), Text(ListColumnOf(column).title));
  }
  dialog.Close();
  ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));
}

TEST_F(ProcessesHeaderTest, TheTotalsFreezeWhilePaused) {
  StartWith(OnePerCategory());
  ASSERT_TRUE(DiskHeaderReads(L"I/O - Disk 50%"));
  SendCommand(static_cast<int>(CommandId::kPauseUpdates));
  ASSERT_TRUE(Pump(
      [this] { return app().processes().state().updates == controllers::UpdateMode::kPaused; }));
  processes().SetDiskIdle(0);
  TakeSnapshot();
  TakeSnapshot();
  EXPECT_EQ(HeaderText(ProcessColumn::kIo), L"I/O - Disk 50%") << "frozen";
  SendCommand(static_cast<int>(CommandId::kPauseUpdates));
  EXPECT_TRUE(DiskHeaderReads(L"I/O - Disk 100%"));
}

TEST_F(ProcessesHeaderTest, TheDefaultWidthsFitTheWidestTotals) {
  StartWith(OnePerCategory());
  EXPECT_TRUE(Fits(ProcessColumn::kCpu, Format(IDS_HEADER_CPU, 100)));
  EXPECT_TRUE(Fits(ProcessColumn::kMemoryPercent, Format(IDS_HEADER_MEMORY, 100)));
  EXPECT_TRUE(Fits(ProcessColumn::kIo, Format(IDS_HEADER_DISK, 100)));
  EXPECT_TRUE(Fits(ProcessColumn::kNetwork, Format(IDS_HEADER_NETWORK, std::wstring(L"999.9"))));
}

TEST_F(ProcessesHeaderTest, ThemeSwitchesKeepTheTotalsAndTheCountsFlat) {
  StartWith(OnePerCategory(), settings::ThemeSetting::kDark);
  ASSERT_TRUE(DiskHeaderReads(L"I/O - Disk 50%"));
  Quiesce();
  const GdiSettle before = SettleGdi();
  const CountsGuard guard;
  for (int i = 0; i < kThemeSwitches; ++i) {
    ASSERT_NO_FATAL_FAILURE(SwitchTheme(false));
    TakeSnapshot();
    EXPECT_EQ(HeaderText(ProcessColumn::kIo), L"I/O - Disk 50%") << "Light";
    ASSERT_NO_FATAL_FAILURE(SwitchTheme(true));
    TakeSnapshot();
    EXPECT_EQ(HeaderText(ProcessColumn::kIo), L"I/O - Disk 50%") << "Dark";
  }
  Quiesce();
  const GdiSettle after = SettleGdi();
  RecordGdiReading(guard.counts(), guard.at());
  guard.ExpectFlat(std::format(L"before: {} | after: {}", SettleText(before), SettleText(after)));
}

}  // namespace
}  // namespace qi::ui::test
