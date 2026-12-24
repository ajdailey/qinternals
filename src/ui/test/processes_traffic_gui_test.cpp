// The Processes tab's Memory %, Network and Disk columns: in the default layout and offered checked
// by the Columns dialog; a rate from each session in its cell; "(administrator)" from an unelevated
// counters source; one network session, which the two tabs share, and one disk session over 50
// switches between the Processes and Network tabs, with the GDI and USER counts flat (the fixture's
// stall check fails a UI task over 100 ms); the cells of every counter status and of Memory %; and
// Disk's shade in both themes.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "gdi_settle.h"
#include "mock_processes.h"
#include "processes_tab_fixture.h"
#include "qi/controllers/processes_controller.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/highlight.h"
#include "qi/snapshot/process_activity.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/ui/column_dialogs.h"
#include "qi/ui/main_window.h"
#include "qi/ui/network_page.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/row_colors.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui::test {
namespace {

using services::CounterStatus;
using services::CounterSubscriber;

constexpr std::size_t kCellLength = 256;
constexpr int kSwitches = 50;
constexpr std::chrono::seconds kRateBound{30};
constexpr std::uint32_t kPid = 1000;

class ProcessesTrafficTest : public ProcessesTabTest {
 protected:
  [[nodiscard]] bool TrafficIs(CounterStatus status) {
    return Pump([this, status] { return app().processes().state().traffic.status == status; });
  }
  [[nodiscard]] bool DiskIs(CounterStatus status) {
    return Pump(
        [this, status] { return app().processes().state().disk_counters.status == status; });
  }
};

TEST_F(ProcessesTrafficTest, TheDefaultLayoutShowsTheCountersColumnsAndCounts) {
  StartWith(OnePerCategory());
  EXPECT_GE(page().columns().IndexOf(ProcessColumn::kMemoryPercent), 0);
  EXPECT_GE(page().columns().IndexOf(ProcessColumn::kNetwork), 0);
  EXPECT_EQ(page().columns().IndexOf(ProcessColumn::kDisk),
            page().columns().IndexOf(ProcessColumn::kIo) + 1);
  EXPECT_TRUE(TrafficIs(CounterStatus::kCounting));
  EXPECT_TRUE(counters().counting(CounterSubscriber::kProcessList));
  EXPECT_FALSE(counters().counting(CounterSubscriber::kNetworkList));
  EXPECT_EQ(counters().starts(), 1);
  EXPECT_TRUE(DiskIs(CounterStatus::kCounting));
  EXPECT_EQ(disk_counters().starts(), 1);
}

// The two cells in the window hold what each session counted for the row's process: one read of
// 5 MB and one send of 1.25 MB in a second. Another process has none.
TEST_F(ProcessesTrafficTest, EachCellShowsItsSessionsRate) {
  std::vector<MockProcess> processes = OnePerCategory();
  MockProcess counted;
  counted.key = {.pid = kCountedPid, .create_time = 1};
  counted.name = L"mockcounted.exe";
  processes.push_back(std::move(counted));
  StartWith(std::move(processes));
  const auto shows = [this](ProcessColumn column, const std::wstring& text) {
    const auto deadline = std::chrono::steady_clock::now() + kRateBound;
    std::wstring cell;
    // An arrangement reads the counts of the last update: a snapshot after it shows them.
    while (cell != text && std::chrono::steady_clock::now() < deadline && !HasFatalFailure()) {
      TakeSnapshot();
      cell = Cell(RowOf(L"mockcounted.exe"), column);
    }
    return cell;
  };
  EXPECT_EQ(shows(ProcessColumn::kDisk, L"5.0 MB/s"), L"5.0 MB/s");
  EXPECT_EQ(shows(ProcessColumn::kNetwork, L"10.0 Mbps"), L"10.0 Mbps");
  EXPECT_EQ(Cell(RowOf(L"mockplain.exe"), ProcessColumn::kDisk), L"");
  EXPECT_EQ(Cell(RowOf(L"mockplain.exe"), ProcessColumn::kNetwork), L"");
  // Paused, both stay over a tab switch, read before the new sessions' first updates.
  SendCommand(static_cast<int>(CommandId::kPauseUpdates));
  SendCommand(static_cast<int>(CommandId::kTab5));
  SendCommand(static_cast<int>(CommandId::kTab1));
  EXPECT_EQ(Cell(RowOf(L"mockcounted.exe"), ProcessColumn::kDisk), L"5.0 MB/s");
  EXPECT_EQ(Cell(RowOf(L"mockcounted.exe"), ProcessColumn::kNetwork), L"10.0 Mbps");
}

// Hidden, the column ends its session; shown again, it starts one.
TEST_F(ProcessesTrafficTest, TheDiskSessionEndsWithItsColumn) {
  StartWith(OnePerCategory());
  ASSERT_TRUE(DiskIs(CounterStatus::kCounting));
  const snapshot::ColumnLayout shown = app().processes().state().columns;
  const std::array<ProcessColumn, 1> network{ProcessColumn::kNetwork};
  app().processes().SetColumns(shown.WithShown(network));
  EXPECT_TRUE(Pump([this] { return !disk_counters().running(); }));
  EXPECT_TRUE(counters().running());
  app().processes().SetColumns(shown);
  EXPECT_TRUE(DiskIs(CounterStatus::kCounting));
  EXPECT_EQ(disk_counters().starts(), 2);
}

TEST_F(ProcessesTrafficTest, TheColumnsDialogOffersThemChecked) {
  StartWith(OnePerCategory());
  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kColumns));
  auto& dialog = dynamic_cast<ColumnsDialog&>(*app().window().processes_dialog());
  for (const ProcessColumn column :
       {ProcessColumn::kMemoryPercent, ProcessColumn::kNetwork, ProcessColumn::kDisk}) {
    const int item = static_cast<int>(column);
    std::wstring text(kCellLength, L'\0');
    ListView_GetItemText(dialog.list(), item, 0, text.data(), static_cast<int>(text.size()));
    EXPECT_EQ(std::wstring(text.c_str()), Text(ListColumnOf(column).title));
    EXPECT_NE(ListView_GetCheckState(dialog.list(), item), FALSE);
  }
  dialog.Close();
  ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));
}

TEST_F(ProcessesTrafficTest, AnUnelevatedSourceShowsAdministrator) {
  set_elevated(false);
  StartWith(OnePerCategory());
  ASSERT_TRUE(TrafficIs(CounterStatus::kAdministrator));
  EXPECT_EQ(Cell(RowOf(L"mockplain.exe"), ProcessColumn::kNetwork), L"(administrator)");
  EXPECT_EQ(Cell(RowOf(L"System Idle Process"), ProcessColumn::kNetwork), L"");
  EXPECT_EQ(counters().starts(), 0) << "no session is attempted";
  ASSERT_TRUE(DiskIs(CounterStatus::kAdministrator));
  EXPECT_EQ(Cell(RowOf(L"mockplain.exe"), ProcessColumn::kDisk), L"(administrator)");
  EXPECT_EQ(Cell(RowOf(L"System Idle Process"), ProcessColumn::kDisk), L"");
  EXPECT_EQ(disk_counters().starts(), 0);
}

// A tab switch hides the Processes tab before it shows the Network tab: the network session stays.
// The disk session, which the Network tab does not use, stays over a switch away and back before
// the posted stop runs. The first selection of the Network tab creates its page, whose windows and
// image list stay, so it comes before the guard.
TEST_F(ProcessesTrafficTest, FiftyTabSwitchesKeepEachSessionAndTheCountsFlat) {
  Start();
  ASSERT_TRUE(TrafficIs(CounterStatus::kCounting));
  SendCommand(static_cast<int>(CommandId::kTab5));
  ASSERT_TRUE(Pump([this] { return app().window().network_page().rows() != nullptr; }));
  SendCommand(static_cast<int>(CommandId::kTab1));
  ASSERT_TRUE(DiskIs(CounterStatus::kCounting));
  Quiesce();
  const int disk_starts = disk_counters().starts();
  const GdiSettle before = SettleGdi();
  const CountsGuard guard;
  for (int i = 0; i < kSwitches; ++i) {
    SendCommand(static_cast<int>(CommandId::kTab5));
    SendCommand(static_cast<int>(CommandId::kTab1));
    Quiesce();
  }
  const GdiSettle after = SettleGdi();
  RecordGdiReading(guard.counts(), guard.at());
  guard.ExpectFlat(std::format(L"before: {} | after: {}", SettleText(before), SettleText(after)));
  EXPECT_EQ(counters().starts(), 1);
  EXPECT_TRUE(counters().running());
  EXPECT_EQ(disk_counters().starts(), disk_starts);
  EXPECT_TRUE(disk_counters().running());
  EXPECT_EQ(counters().counts(CounterSubscriber::kNetworkList), kSwitches + 1);
}

// No window: CellText of the two columns over the GUI's string table.
TEST(TrafficCellTextTest, MemoryPercentHasOneDecimalAndABlankWithoutADenominator) {
  constexpr std::uint64_t kPhysical = 1000;
  const CellWords words = CellWords::Load();
  snapshot::ProcessRow row;
  row.key = {.pid = kPid, .create_time = 1};
  row.private_working_set = kPhysical / 4;
  EXPECT_EQ(CellText(row, ProcessColumn::kMemoryPercent, words, {.physical_bytes = kPhysical}),
            L"25.0");
  EXPECT_EQ(CellText(row, ProcessColumn::kMemoryPercent, words), L"") << "no physical size";
  row.private_working_set = 0;
  EXPECT_EQ(CellText(row, ProcessColumn::kMemoryPercent, words, {.physical_bytes = kPhysical}),
            L"");
  row.private_working_set = 1;
  EXPECT_EQ(CellText(row, ProcessColumn::kMemoryPercent, words,
                     {.physical_bytes = kPhysical * kPhysical}),
            words.below_tenth);
}

TEST(TrafficCellTextTest, EveryCounterStatusHasItsNetworkCell) {
  constexpr std::uint64_t kTenMbps = 1'250'000;  // Bytes per second.
  const CellWords words = CellWords::Load();
  snapshot::ProcessRow row;
  row.key = {.pid = kPid, .create_time = 1};
  snapshot::ProcessTraffic traffic;
  traffic.by_pid[kPid] = {.send_rate = kTenMbps / 2, .receive_rate = kTenMbps / 2};
  const auto cell = [&](CounterStatus status, const snapshot::ProcessRow& shown) {
    return CellText(shown, ProcessColumn::kNetwork, words,
                    {.traffic_status = status, .traffic = &traffic});
  };
  EXPECT_EQ(cell(CounterStatus::kOff, row), L"");
  EXPECT_EQ(cell(CounterStatus::kStarting, row), L"");
  EXPECT_EQ(cell(CounterStatus::kAdministrator, row), L"(administrator)");
  EXPECT_EQ(cell(CounterStatus::kUnavailable, row), L"(unavailable)");
  EXPECT_EQ(cell(CounterStatus::kCounting, row), L"10.0 Mbps");
  traffic.by_pid[kPid] = {.send_rate = 1};
  EXPECT_EQ(cell(CounterStatus::kCounting, row), Filled(words.mbps, words.below_tenth));
  snapshot::ProcessRow other = row;
  other.key.pid = kPid + 1;
  EXPECT_EQ(cell(CounterStatus::kCounting, other), L"") << "uncounted";
  snapshot::ProcessRow idle;
  idle.kind = snapshot::RowKind::kIdle;
  EXPECT_EQ(cell(CounterStatus::kAdministrator, idle), L"") << "no process behind it";
}

// MB/s of 2^20 bytes, read plus write; a PID used again shows nothing of the process before it.
TEST(TrafficCellTextTest, EveryCounterStatusHasItsDiskCell) {
  constexpr std::uint64_t kMegabyte = 1'048'576;
  const CellWords words = CellWords::Load();
  snapshot::ProcessRow row;
  row.key = {.pid = kPid, .create_time = 1};
  snapshot::ProcessDisk disk;
  disk.by_pid[kPid] = {.read_rate = 2 * kMegabyte, .write_rate = kMegabyte / 2, .rated_from = 2};
  const auto cell = [&](CounterStatus status) {
    return CellText(row, ProcessColumn::kDisk, words, {.disk_status = status, .disk = &disk});
  };
  EXPECT_EQ(cell(CounterStatus::kStarting), L"");
  EXPECT_EQ(cell(CounterStatus::kAdministrator), L"(administrator)");
  EXPECT_EQ(cell(CounterStatus::kUnavailable), L"(unavailable)");
  EXPECT_EQ(cell(CounterStatus::kCounting), L"2.5 MB/s");
  row.key.create_time = 3;
  EXPECT_EQ(cell(CounterStatus::kCounting), L"") << "a PID used again";
}

// The largest rate shown takes the palette's `heat`, in both themes.
TEST(TrafficCellTextTest, DiskShadesByItsOwnRate) {
  snapshot::ArrangedRow row;
  row.heat.disk = 1;
  for (const bool dark : {false, true}) {
    const Palette palette = PaletteFor(dark);
    const CellColors plain = RowColors(row, palette, snapshot::HighlightPalette());
    EXPECT_EQ(ShadedColors(row, ProcessColumn::kDisk, palette, plain).fill, palette.heat) << dark;
    EXPECT_EQ(ShadedColors(row, ProcessColumn::kIo, palette, plain), plain) << dark;
  }
}

}  // namespace
}  // namespace qi::ui::test
