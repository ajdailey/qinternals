// The Processes tab's header totals: each column's total in its header (the mock disk at 50%, the
// mock adapter's traffic), none on a hidden column, the totals frozen while paused, the default
// widths fitting the widest totals at 100% to 200% scale, and Light, Dark and theme switches with
// the GDI and USER counts flat (the fixture's stall check fails a UI task over 100 ms). The header
// items' UI Automation names are in uia_names_test.cpp.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

#include "gdi_settle.h"
#include "mock_processes.h"
#include "processes_tab_fixture.h"
#include "qi/snapshot/column_layout.h"
#include "qi/ui/main_window.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui::test {
namespace {

constexpr std::size_t kTextLength = 256;
constexpr int kThemeSwitches = 5;
constexpr int kFullScale = 100;
// The display scales the default widths fit, in percent.
constexpr std::array kScales{100, 125, 150, 175, 200};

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
  // Takes snapshots until the Disk header reads `text`.
  [[nodiscard]] bool DiskHeaderReads(const std::wstring& text) {
    return Pump([this, &text] {
      if (HeaderText(ProcessColumn::kDisk) == text) {
        return true;
      }
      TakeSnapshot();
      return false;
    });
  }
  // Whether `text` fits `column`'s width in the layout at each scale in kScales: the header's
  // font and text margins scaled from the header's DPI to the scale's. A failure names each scale
  // with the pixels needed and available.
  [[nodiscard]] ::testing::AssertionResult FitsAtEveryScale(ProcessColumn column,
                                                            const std::wstring& text) {
    const snapshot::ColumnLayout& layout = app().processes().state().columns;
    const auto shown = std::ranges::find(layout.columns(), column, &snapshot::ShownColumn::column);
    if (shown == layout.columns().end()) {
      return ::testing::AssertionFailure() << "not shown";
    }
    const HWND header = ListView_GetHeader(list());
    const int dpi = static_cast<int>(GetDpiForWindow(header));
    LOGFONTW font{};
    if (dpi == 0 || GetObjectW(std::bit_cast<HFONT>(SendMessageW(header, WM_GETFONT, 0, 0)),
                               sizeof(font), &font) == 0) {
      return ::testing::AssertionFailure() << "no header font";
    }
    const int margins = 2 * Header_GetBitmapMargin(header);
    const LONG height = font.lfHeight;
    const wil::unique_hdc_window dc = wil::GetDC(header);
    std::wstring failures;
    for (const int scale : kScales) {
      const int scale_dpi = MulDiv(USER_DEFAULT_SCREEN_DPI, scale, kFullScale);
      font.lfHeight = MulDiv(height, scale_dpi, dpi);
      const wil::unique_hfont scaled(CreateFontIndirectW(&font));
      const auto selected = wil::SelectObject(dc.get(), scaled.get());
      SIZE size{};
      static_cast<void>(
          GetTextExtentPoint32W(dc.get(), text.c_str(), static_cast<int>(text.size()), &size));
      const int needed = size.cx + MulDiv(margins, scale_dpi, dpi);
      const int available = MulDiv(shown->width, scale_dpi, USER_DEFAULT_SCREEN_DPI);
      if (needed > available) {
        failures.append(std::format(L"{}{}%: needs {} px, has {} px",
                                    failures.empty() ? L"" : L"; ", scale, needed, available));
      }
    }
    if (failures.empty()) {
      return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure() << text << L" at " << failures;
  }
};

[[nodiscard]] bool StartsAndEnds(const std::wstring& text, const std::wstring& start,
                                 const std::wstring& end) {
  return text.size() > start.size() + end.size() && text.starts_with(start) && text.ends_with(end);
}

TEST_F(ProcessesHeaderTest, EachColumnShowsItsTotal) {
  StartWith(OnePerCategory());
  ASSERT_TRUE(DiskHeaderReads(L"Disk 50%"));
  EXPECT_TRUE(StartsAndEnds(HeaderText(ProcessColumn::kCpu), L"CPU ", L"%"))
      << HeaderText(ProcessColumn::kCpu);
  EXPECT_TRUE(StartsAndEnds(HeaderText(ProcessColumn::kMemoryPercent), L"Memory ", L"%"))
      << HeaderText(ProcessColumn::kMemoryPercent);
  EXPECT_TRUE(StartsAndEnds(HeaderText(ProcessColumn::kNetwork), L"Network ", L" Mbps"))
      << HeaderText(ProcessColumn::kNetwork);
  EXPECT_EQ(HeaderText(ProcessColumn::kPid), Text(IDS_COLUMN_PID)) << "no total";
  EXPECT_EQ(HeaderText(ProcessColumn::kIo), Text(IDS_COLUMN_IO)) << "no total";
}

TEST_F(ProcessesHeaderTest, AHiddenColumnHasNoTotal) {
  StartWith(OnePerCategory());
  ASSERT_TRUE(DiskHeaderReads(L"Disk 50%"));
  const snapshot::ColumnLayout& shown = app().processes().state().columns;
  std::vector<ProcessColumn> kept;
  for (const snapshot::ShownColumn& column : shown.columns()) {
    if (column.column != ProcessColumn::kDisk) {
      kept.push_back(column.column);
    }
  }
  app().processes().SetColumns(shown.WithShown(kept));
  ASSERT_TRUE(Pump([this] { return page().columns().IndexOf(ProcessColumn::kDisk) < 0; }));
  TakeSnapshot();
  for (const std::wstring& text : HeaderTexts()) {
    EXPECT_EQ(text.find(L"Disk"), std::wstring::npos) << text;
  }
}

TEST_F(ProcessesHeaderTest, TheTotalsFreezeWhilePaused) {
  StartWith(OnePerCategory());
  ASSERT_TRUE(DiskHeaderReads(L"Disk 50%"));
  SendCommand(static_cast<int>(CommandId::kPauseUpdates));
  ASSERT_TRUE(Pump(
      [this] { return app().processes().state().updates == controllers::UpdateMode::kPaused; }));
  processes().SetDiskIdle(0);
  // The paused page keeps its rows, so TakeSnapshot would wait for rows that never show.
  const std::uint64_t takes = processes().takes();
  StartTimer(kFastTimer);
  ASSERT_TRUE(Pump([this, takes] { return processes().takes() >= takes + 3; }));
  EXPECT_EQ(HeaderText(ProcessColumn::kDisk), L"Disk 50%") << "frozen";
  SendCommand(static_cast<int>(CommandId::kPauseUpdates));
  EXPECT_TRUE(Pump([this] { return HeaderText(ProcessColumn::kDisk) == L"Disk 100%"; }));
}

TEST_F(ProcessesHeaderTest, TheDefaultWidthsFitTheWidestTotals) {
  StartWith(OnePerCategory());
  EXPECT_TRUE(FitsAtEveryScale(ProcessColumn::kCpu, Format(IDS_HEADER_CPU, 100)));
  EXPECT_TRUE(FitsAtEveryScale(ProcessColumn::kMemoryPercent, Format(IDS_HEADER_MEMORY, 100)));
  EXPECT_TRUE(FitsAtEveryScale(ProcessColumn::kDisk, Format(IDS_HEADER_DISK, 100)));
  // MbpsText's widest forms: one decimal below 100 Mbps, five whole digits below 100 Gbps.
  EXPECT_TRUE(
      FitsAtEveryScale(ProcessColumn::kNetwork, Format(IDS_HEADER_NETWORK, std::wstring(L"99.9"))));
  EXPECT_TRUE(FitsAtEveryScale(ProcessColumn::kNetwork,
                               Format(IDS_HEADER_NETWORK, std::wstring(L"10000"))));
}

TEST_F(ProcessesHeaderTest, ThemeSwitchesKeepTheTotalsAndTheCountsFlat) {
  StartWith(OnePerCategory(), settings::ThemeSetting::kDark);
  ASSERT_TRUE(DiskHeaderReads(L"Disk 50%"));
  // A switch each way before the guard, as ThemeTest's: the first switch to Light leaves a solid
  // brush and an edit border's region (a GDI trace) that later switches do not add to.
  ASSERT_NO_FATAL_FAILURE(SwitchTheme(false));
  ASSERT_NO_FATAL_FAILURE(SwitchTheme(true));
  Quiesce();
  const GdiSettle before = SettleGdi();
  const CountsGuard guard;
  for (int i = 0; i < kThemeSwitches; ++i) {
    ASSERT_NO_FATAL_FAILURE(SwitchTheme(false));
    TakeSnapshot();
    EXPECT_EQ(HeaderText(ProcessColumn::kDisk), L"Disk 50%") << "Light";
    ASSERT_NO_FATAL_FAILURE(SwitchTheme(true));
    TakeSnapshot();
    EXPECT_EQ(HeaderText(ProcessColumn::kDisk), L"Disk 50%") << "Dark";
  }
  Quiesce();
  const GdiSettle after = SettleGdi();
  RecordGdiReading(guard.counts(), guard.at());
  guard.ExpectFlat(std::format(L"before: {} | after: {}", SettleText(before), SettleText(after)));
}

}  // namespace
}  // namespace qi::ui::test
