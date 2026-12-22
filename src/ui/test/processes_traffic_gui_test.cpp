// The Processes tab's Memory % and Network columns: both in the default layout and offered checked
// by the Columns dialog; "(administrator)" from an unelevated counters source; one session over 50
// switches between the Processes and Network tabs, which share it, with the GDI and USER counts
// flat (the fixture's stall check fails a UI task over 100 ms); and the cells of every counter
// status and of Memory %.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <string>

#include "gdi_settle.h"
#include "mock_processes.h"
#include "processes_tab_fixture.h"
#include "qi/controllers/processes_controller.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_counters_service.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/process_traffic.h"
#include "qi/ui/column_dialogs.h"
#include "qi/ui/main_window.h"
#include "qi/ui/network_page.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui::test {
namespace {

using services::CounterStatus;
using services::CounterSubscriber;

constexpr std::size_t kCellLength = 256;
constexpr int kSwitches = 50;
constexpr std::uint32_t kPid = 1000;

class ProcessesTrafficTest : public ProcessesTabTest {
 protected:
  [[nodiscard]] bool TrafficIs(CounterStatus status) {
    return Pump([this, status] { return app().processes().state().traffic.status == status; });
  }
};

TEST_F(ProcessesTrafficTest, TheDefaultLayoutShowsMemoryPercentAndNetworkAndCounts) {
  StartWith(OnePerCategory());
  EXPECT_GE(page().columns().IndexOf(ProcessColumn::kMemoryPercent), 0);
  EXPECT_GE(page().columns().IndexOf(ProcessColumn::kNetwork), 0);
  EXPECT_TRUE(TrafficIs(CounterStatus::kCounting));
  EXPECT_TRUE(counters().counting(CounterSubscriber::kProcessList));
  EXPECT_FALSE(counters().counting(CounterSubscriber::kNetworkList));
  EXPECT_EQ(counters().starts(), 1);
}

TEST_F(ProcessesTrafficTest, TheColumnsDialogOffersBothChecked) {
  StartWith(OnePerCategory());
  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kColumns));
  auto& dialog = dynamic_cast<ColumnsDialog&>(*app().window().processes_dialog());
  for (const ProcessColumn column : {ProcessColumn::kMemoryPercent, ProcessColumn::kNetwork}) {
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
}

// A tab switch hides the Processes tab before it shows the Network tab: the session stays. The
// first selection of the Network tab creates its page, whose windows and image list stay, so it
// comes before the guard.
TEST_F(ProcessesTrafficTest, FiftyTabSwitchesKeepOneSessionAndTheCountsFlat) {
  Start();
  ASSERT_TRUE(TrafficIs(CounterStatus::kCounting));
  SendCommand(static_cast<int>(CommandId::kTab5));
  ASSERT_TRUE(Pump([this] { return app().window().network_page().rows() != nullptr; }));
  SendCommand(static_cast<int>(CommandId::kTab1));
  Quiesce();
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

}  // namespace
}  // namespace qi::ui::test
