// The Network tab over the real endpoint tables, with the counters over a scripted source
// (CountingCounters): more
// rows than one IPv4 TCP table call returns, the new and closed marks for one interval in Light and
// Dark, nothing read or looked up while the tab is hidden or the window minimized, a theme switch
// with rows shown, GDI and USER counts over tab switches, the stall check across population,
// updates, filter typing and the context menu, each row's description, the status part's width,
// Column Sets disabled on the tab, the columns and sort, and the rate cells before a rate is known.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "gdi_settle.h"
#include "network_tab_fixture.h"
#include "qi/controllers/network_controller.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_counters_service.h"
#include "qi/services/network_service.h"
#include "qi/settings/settings.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/network_columns.h"
#include "qi/ui/column_dialogs.h"
#include "qi/ui/main_window.h"
#include "qi/ui/network_cells.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"

namespace qi::ui::test {
namespace {

using native::testing::LoopbackSocket;
using services::EndpointMark;
constexpr services::CounterSubscriber kNetworkList = services::CounterSubscriber::kNetworkList;
using snapshot::NetworkColumn;

// More than 818 IPv4 TCP rows: the list holds every row of a large table.
constexpr std::size_t kManyListeners = 1000;
constexpr int kResizeStep = 40;  // Pixels a hidden page is resized by.
constexpr std::uint64_t kManyLost = 1234567;

class NetworkMarksTest : public NetworkTabTest {
 protected:
  // A new listener's row is marked new, then unmarked at the next snapshot; closed, it stays
  // marked closed for one snapshot, then goes. Each fill is the palette's. A failure counts the
  // arrangements that marked the row: marked but not seen points at the pump, never marked at the
  // controller.
  void ExpectMarksForOneInterval(bool dark) {
    const Palette palette = PaletteFor(dark);
    const std::size_t from = network().RecordArrangements();
    Result<LoopbackSocket> listener = LoopbackSocket::Listen(false);
    ASSERT_TRUE(listener.has_value());
    const std::uint16_t port = listener->port();
    const auto marked = [this, port](std::optional<EndpointMark> mark) {
      return RowsShow(
          [&](const services::NetworkRows& /*rows*/) { return ListenerMark(port) == mark; });
    };
    const auto arranged = [this, port, from](EndpointMark mark) {
      std::size_t marking = 0;
      for (std::size_t call = from; call < network().arranges(); ++call) {
        const std::shared_ptr<const services::NetworkRows> rows = network().arranged(call);
        const auto marks = [port, mark](const services::ShownEndpoint& row) {
          return row.row.pid == GetCurrentProcessId() && row.row.local_port == port &&
                 row.mark == mark;
        };
        if (rows && std::ranges::any_of(rows->rows, marks)) {
          ++marking;
        }
      }
      return std::format("{} of {} arrangements marked it; watches {}", marking,
                         network().arranges() - from, network().watches());
    };
    const auto fill = [this, port] {
      return NetworkFill(CapturedWindow(network_page().list()), ListenerRow(port),
                         NetworkColumn::kState);
    };
    ASSERT_TRUE(marked(EndpointMark::kNew)) << arranged(EndpointMark::kNew);
    EXPECT_EQ(fill(), palette.added) << "new";
    ASSERT_TRUE(marked(EndpointMark::kNone));
    EXPECT_EQ(fill(), palette.field) << "one interval later";
    listener->Close();
    ASSERT_TRUE(marked(EndpointMark::kClosed)) << arranged(EndpointMark::kClosed);
    EXPECT_EQ(fill(), palette.closed) << "closed";
    ASSERT_TRUE(marked(std::nullopt)) << "gone one interval later";
  }
};

TEST_F(NetworkTabTest, MoreThan818TcpRowsAreListedEachPortPresent) {
  const std::vector<LoopbackSocket> listeners = Listeners(kManyListeners);
  ASSERT_EQ(listeners.size(), kManyListeners);
  Start();
  ShowNetwork();
  ASSERT_TRUE(RowsShow([&](const services::NetworkRows& /*rows*/) {
    return std::ranges::all_of(listeners, [this](const LoopbackSocket& listener) {
      return ListenerRow(listener.port()) >= 0;
    });
  })) << "every listener's port";
  EXPECT_GT(ListView_GetItemCount(network_page().list()), static_cast<int>(kManyListeners));
  RecordProperty("network_rows", ListView_GetItemCount(network_page().list()));
}

TEST_F(NetworkMarksTest, NewAndClosedRowsAreMarkedForOneIntervalInLight) {
  Start(settings::ThemeSetting::kLight);
  ShowNetwork();
  ExpectMarksForOneInterval(false);
}

TEST_F(NetworkMarksTest, NewAndClosedRowsAreMarkedForOneIntervalInDark) {
  Start(settings::ThemeSetting::kDark);
  ShowNetwork();
  ExpectMarksForOneInterval(true);
}

// Hidden, no table is read, the list does not count, no rows apply and no address is looked up, a
// resize included; shown again, the first rows arranged are marked against nothing (later rows,
// which a slow pump can reach first, are marked against them). Minimized, the same.
TEST_F(NetworkTabTest, AHiddenTabReadsNothingAndShownAgainMarksNothing) {
  Start();
  PumpFor(2 * kNetworkInterval);
  EXPECT_EQ(network().watches(), 0);
  EXPECT_EQ(network().takes(), 0);
  EXPECT_EQ(counters().counts(kNetworkList), 0);
  EXPECT_EQ(network_page().rows(), nullptr);
  ShowNetwork();
  EXPECT_EQ(network().watches(), 1);
  EXPECT_EQ(counters().counts(kNetworkList), 1);
  SendCommand(static_cast<int>(CommandId::kTab1));
  EXPECT_FALSE(network().watching());
  EXPECT_FALSE(counters().counting(kNetworkList));
  const std::shared_ptr<const services::NetworkRows> hidden = network_page().rows();
  const int resolves = network().resolves();
  Result<LoopbackSocket> listener = LoopbackSocket::Listen(false);
  ASSERT_TRUE(listener.has_value());
  RECT frame{};
  ASSERT_NE(GetWindowRect(app().window().hwnd(), &frame), FALSE);
  static_cast<void>(SetWindowPos(
      app().window().hwnd(), nullptr, 0, 0, frame.right - frame.left + kResizeStep,
      frame.bottom - frame.top + kResizeStep, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
  PumpFor(3 * kNetworkInterval);
  EXPECT_EQ(network().watches(), 1);
  EXPECT_EQ(network().takes(), 0);
  EXPECT_EQ(counters().counts(kNetworkList), 1);
  EXPECT_EQ(network().resolves(), resolves) << "no lookup while hidden";
  EXPECT_EQ(network_page().rows(), hidden) << "no snapshot applied while hidden";
  const std::size_t shown_at = network().RecordArrangements();
  SendCommand(static_cast<int>(CommandId::kTab5));
  // Sequences of the hidden rows, the first arrangement after the show and the rows shown.
  const auto sequences = [&] {
    const auto sequence = [](const std::shared_ptr<const services::NetworkRows>& rows) {
      return rows ? std::to_string(rows->snapshot->sequence) : std::string("none");
    };
    return "hidden " + sequence(hidden) + ", first " + sequence(network().arranged(shown_at)) +
           ", shown " + sequence(network_page().rows());
  };
  ASSERT_TRUE(RowsShow([&](const services::NetworkRows& rows) {
    return rows.snapshot != hidden->snapshot && ListenerRow(listener->port()) >= 0;
  })) << sequences();
  const std::shared_ptr<const services::NetworkRows> first = network().arranged(shown_at);
  ASSERT_NE(first, nullptr) << "the first arrangement after the show";
  EXPECT_NE(first->snapshot, hidden->snapshot) << sequences();
  EXPECT_EQ(first->previous, nullptr);
  const std::uint16_t port = listener->port();
  EXPECT_TRUE(std::ranges::any_of(first->rows, [port](const services::ShownEndpoint& row) {
    return row.row.pid == GetCurrentProcessId() && row.row.local_port == port;
  })) << "the listener opened while hidden";
  EXPECT_TRUE(std::ranges::all_of(first->rows, [](const services::ShownEndpoint& row) {
    return row.mark == EndpointMark::kNone;
  })) << "the listener opened while hidden is not new";

  static_cast<void>(ShowWindow(app().window().hwnd(), SW_SHOWMINNOACTIVE));
  ASSERT_TRUE(Pump([this] { return IsIconic(app().window().hwnd()) != FALSE; }));
  const std::shared_ptr<const services::NetworkRows> minimized = network_page().rows();
  const int minimized_resolves = network().resolves();
  PumpFor(2 * kNetworkInterval);
  EXPECT_FALSE(network().watching());
  EXPECT_EQ(network().resolves(), minimized_resolves) << "no lookup while minimized";
  EXPECT_EQ(network_page().rows(), minimized) << "no snapshot applied while minimized";
  static_cast<void>(ShowWindow(app().window().hwnd(), SW_SHOWNOACTIVATE));
  ASSERT_TRUE(Pump([this] { return network().watching(); })) << "restored";
  Settle();
}

// Paused with a new row shown, a switch to Dark keeps the rows and draws the mark in Dark's fill.
// Paused first, then Refresh Now: no arrangement of the watch lands after the new row shows.
TEST_F(NetworkTabTest, AThemeSwitchKeepsTheRowsAndRestylesTheMarks) {
  Start(settings::ThemeSetting::kLight);
  ShowNetwork();
  SendCommand(static_cast<int>(CommandId::kPauseUpdates));
  ASSERT_EQ(network_state().updates, controllers::UpdateMode::kPaused);
  Result<LoopbackSocket> listener = LoopbackSocket::Listen(false);
  ASSERT_TRUE(listener.has_value());
  const std::uint16_t port = listener->port();
  SendCommand(static_cast<int>(CommandId::kRefreshNow));
  ASSERT_TRUE(RowsShow([&](const services::NetworkRows& /*rows*/) {
    return ListenerMark(port) == EndpointMark::kNew;
  }));
  const std::shared_ptr<const services::NetworkRows> shown = network_page().rows();
  SwitchTheme(true);
  EXPECT_EQ(network_page().rows(), shown);
  EXPECT_EQ(ListView_GetItemCount(network_page().list()), static_cast<int>(shown->rows.size()));
  EXPECT_EQ(ListView_GetBkColor(network_page().list()), PaletteFor(true).field);
  EXPECT_EQ(
      NetworkFill(CapturedWindow(network_page().list()), ListenerRow(port), NetworkColumn::kState),
      PaletteFor(true).added);
}

TEST_F(NetworkTabTest, FiftyTabSwitchesWithRowsShownLeaveTheCountsFlat) {
  Start();
  ShowNetwork();
  Quiesce();
  const GdiSettle before = SettleGdi();
  const CountsGuard guard;
  for (int i = 0; i < kTabSwitches; ++i) {
    SendCommand(static_cast<int>(CommandId::kTab1));
    SendCommand(static_cast<int>(CommandId::kTab5));
    Quiesce();
  }
  const GdiSettle after = SettleGdi();
  RecordGdiReading(guard.counts(), guard.at());
  guard.ExpectFlat(std::format(L"before: {} | after: {}", SettleText(before), SettleText(after)));
}

// The fixture's stall check fails a UI task over 100 ms in any of these.
TEST_F(NetworkTabTest, PopulationUpdatesFilterTypingAndTheMenuStallNoUiTask) {
  const std::vector<LoopbackSocket> listeners = Listeners(kManyListeners);
  Start();
  ShowNetwork();
  ASSERT_TRUE(RowsShow([&](const services::NetworkRows& /*rows*/) {
    return ListenerRow(listeners.back().port()) >= 0;
  }));
  const std::uint64_t first = network_state().snapshot;
  ASSERT_TRUE(Pump([&] { return network_state().snapshot > first + 2; })) << "updates";
  for (const wchar_t* text : {L"1", L"12", L"127", L"127.0", L""}) {
    static_cast<void>(SetWindowTextW(network_page().filter(), text));
    Settle();
  }
  ContextMenu(network_page().list(), 0, {});
  EXPECT_EQ(menu_disabled(), (std::vector<bool>{false, false})) << "Copy and Copy Address";
}

// Copy copies the row as the list shows it; Copy Address the listener's local end in numbers.
TEST_F(NetworkTabTest, TheContextMenuCopiesTheRowAndTheAddress) {
  Result<LoopbackSocket> listener = LoopbackSocket::Listen(false);
  ASSERT_TRUE(listener.has_value());
  Start();
  ShowNetwork();
  ASSERT_TRUE(RowsShow(
      [&](const services::NetworkRows& /*rows*/) { return ListenerRow(listener->port()) >= 0; }));
  const std::wstring address = std::format(L"127.0.0.1:{}", listener->port());
  ASSERT_NO_FATAL_FAILURE(ContextMenu(network_page().list(), ListenerRow(listener->port()),
                                      {VK_DOWN, VK_DOWN, VK_RETURN}));
  ASSERT_TRUE(Pump([&address] { return ClipboardText() == address; })) << "Copy Address";
  ASSERT_NO_FATAL_FAILURE(
      ContextMenu(network_page().list(), ListenerRow(listener->port()), {VK_DOWN, VK_RETURN}));
  ASSERT_TRUE(Pump([&address] { return ClipboardText() != address; })) << "Copy";
  const std::wstring copied = ClipboardText();
  EXPECT_TRUE(copied.contains(L"\t")) << "tab-separated";
  EXPECT_TRUE(copied.contains(std::to_wstring(GetCurrentProcessId())));
  EXPECT_TRUE(copied.contains(std::to_wstring(listener->port())));
  Settle();
}

// Each row's description names its mark, and the counters' reason where its cells hold none.
TEST_F(NetworkTabTest, EachRowsDescriptionCarriesItsMarkAndCounterReason) {
  Result<LoopbackSocket> server = LoopbackSocket::Listen(false);
  ASSERT_TRUE(server.has_value());
  set_elevated(false);
  Start();
  ShowNetwork();
  ASSERT_TRUE(Pump([this] {
    return network_state().counters.status == services::CounterStatus::kAdministrator;
  }));
  Result<std::pair<LoopbackSocket, LoopbackSocket>> pair = LoopbackSocket::Connect(*server);
  ASSERT_TRUE(pair.has_value());
  const std::uint16_t client = pair->first.port();
  const auto client_row = [this, client] {
    const std::shared_ptr<const services::NetworkRows>& rows = network_page().rows();
    for (std::size_t i = 0; rows && i < rows->rows.size(); ++i) {
      if (rows->rows.at(i).row.local_port == client &&
          rows->rows.at(i).row.pid == GetCurrentProcessId()) {
        return static_cast<int>(i);
      }
    }
    return -1;
  };
  ASSERT_TRUE(RowsShow([&](const services::NetworkRows& rows) {
    const int row = client_row();
    return row >= 0 && rows.rows.at(static_cast<std::size_t>(row)).mark == EndpointMark::kNew;
  }));
  EXPECT_EQ(network_page().DescribeRow(client_row()), L"new, (administrator)");
  EXPECT_EQ(network_page().CellAt(client_row(), NetworkColumn::kSent), L"(administrator)");
  const int listener = ListenerRow(server->port());
  ASSERT_GE(listener, 0);
  EXPECT_EQ(network_page().CellAt(listener, NetworkColumn::kSent), L"")
      << "a listener counts nothing";
  EXPECT_TRUE(network_page().named());
}

// The Network part widens with its text: the counter state and the lost count arrive after it
// first shows.
TEST_F(NetworkTabTest, TheStatusPartWidensForALongerText) {
  Start();
  ShowNetwork();
  const HWND part = app().window().network_status();
  ASSERT_NE(part, nullptr);
  counters().set_lost(kManyLost);
  ASSERT_TRUE(Pump([this] { return network_state().counters.events_lost == kManyLost; }));
  // As wide as the work area, so the notice keeps more than its least width: the layout gives the
  // part its whole text.
  MONITORINFO monitor{};
  monitor.cbSize = sizeof(MONITORINFO);
  ASSERT_NE(
      GetMonitorInfoW(MonitorFromWindow(app().window().hwnd(), MONITOR_DEFAULTTONEAREST), &monitor),
      FALSE);
  RECT frame{};
  ASSERT_NE(GetWindowRect(app().window().hwnd(), &frame), FALSE);
  static_cast<void>(SetWindowPos(app().window().hwnd(), nullptr, monitor.rcWork.left, frame.top,
                                 monitor.rcWork.right - monitor.rcWork.left,
                                 frame.bottom - frame.top, SWP_NOZORDER | SWP_NOACTIVATE));
  Settle();
  const auto width = [](HWND window) {
    RECT placed{};
    static_cast<void>(GetWindowRect(window, &placed));
    return placed.right - placed.left;
  };
  ASSERT_GT(width(app().window().notice()), width(app().window().counters()))
      << "the layout clamps the part: the work area is too narrow";
  EXPECT_GE(width(part), PartTextWidth(part));
}

// View > Column Sets acts on the Processes list: disabled on the Network tab, a saved set's command
// there changes nothing, and back on Processes both work.
TEST_F(NetworkTabTest, ColumnSetsAreDisabledOnTheNetworkTab) {
  Start();
  ASSERT_EQ(app().processes().SaveColumnSet(L"mock set"), snapshot::ColumnSetRefusal::kNone);
  app().processes().SetColumns(snapshot::ColumnLayout().WithShown({}));
  ShowNetwork();
  const HMENU menu = GetMenu(app().window().hwnd());
  const auto grayed = [menu](CommandId id) {
    return (GetMenuState(menu, static_cast<UINT>(id), MF_BYCOMMAND) & MF_GRAYED) != 0;
  };
  EXPECT_TRUE(grayed(CommandId::kSaveColumnSet));
  EXPECT_TRUE(grayed(CommandId::kOrganizeColumnSets));
  EXPECT_TRUE(grayed(CommandId::kColumnSet1));
  SendCommand(static_cast<int>(CommandId::kColumnSet1));
  EXPECT_EQ(app().processes().state().columns.columns().size(), 1U) << "the set is not loaded";
  SendCommand(static_cast<int>(CommandId::kTab1));
  EXPECT_FALSE(grayed(CommandId::kSaveColumnSet));
  EXPECT_FALSE(grayed(CommandId::kOrganizeColumnSets));
  EXPECT_FALSE(grayed(CommandId::kColumnSet1));
  SendCommand(static_cast<int>(CommandId::kColumnSet1));
  EXPECT_EQ(app().processes().state().columns.columns().size(), snapshot::kDefaultColumnCount);
}

// View > Columns adds and removes Created, the rates and the packets, the layout goes to the
// settings the next run reads, and a header click sorts the rows shown.
TEST_F(NetworkTabTest, TheColumnsDialogAndAHeaderClickChangeTheList) {
  Start();
  ShowNetwork();
  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kColumns));
  auto* dialog = dynamic_cast<ColumnsDialog*>(app().window().processes_dialog());
  ASSERT_NE(dialog, nullptr);
  EXPECT_EQ(ListView_GetItemCount(dialog->list()), static_cast<int>(snapshot::kNetworkColumnCount));
  const std::vector<NetworkColumn> added{NetworkColumn::kCreated, NetworkColumn::kSendRate,
                                         NetworkColumn::kReceiveRate, NetworkColumn::kPacketsSent,
                                         NetworkColumn::kPacketsReceived};
  for (const NetworkColumn column : added) {
    ListView_SetCheckState(dialog->list(), static_cast<int>(column), TRUE);
  }
  ProcessesTabTest::Click(*dialog, IDOK);
  ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));
  for (const NetworkColumn column : added) {
    EXPECT_GE(network_page().columns().IndexOf(column), 0) << static_cast<int>(column);
  }
  EXPECT_EQ(Header_GetItemCount(ListView_GetHeader(network_page().list())),
            static_cast<int>(snapshot::kNetworkColumnCount));
  ASSERT_TRUE(Pump([this] {
    return SavedSettings().Value(settings::kNetworkColumnsKey).value_or(L"").contains(L"created");
  })) << "saved for the next run";
  ASSERT_NO_FATAL_FAILURE(Open(CommandId::kColumns));
  dialog = dynamic_cast<ColumnsDialog*>(app().window().processes_dialog());
  ASSERT_NE(dialog, nullptr);
  ListView_SetCheckState(dialog->list(), static_cast<int>(NetworkColumn::kCreated), FALSE);
  ProcessesTabTest::Click(*dialog, IDOK);
  ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));
  EXPECT_EQ(network_page().columns().IndexOf(NetworkColumn::kCreated), -1);

  ClickNetworkHeader(NetworkColumn::kPid);
  ClickNetworkHeader(NetworkColumn::kPid);
  ASSERT_TRUE(RowsShow([this](const services::NetworkRows& rows) {
    return network_state().busy_count == 0 && network_state().order &&
           network_state().order->descending && rows.rows.size() > 1;
  }));
  const std::vector<services::ShownEndpoint>& rows = network_page().rows()->rows;
  EXPECT_TRUE(
      std::ranges::is_sorted(rows, std::ranges::greater(),
                             [](const services::ShownEndpoint& row) { return row.row.pid; }));
}

// No window: a rate cell is blank until the session's first rate interval has ended, beside totals
// that show at once.
TEST(NetworkCellTextTest, ARateIsBlankUntilItIsKnown) {
  constexpr std::uint64_t kKib = 1024;
  const NetworkCellWords words = NetworkCellWords::Load();
  services::ShownEndpoint shown;
  shown.row.state = snapshot::TcpState::kEstablished;
  services::NetworkCounterTable table;
  table.counts[services::CounterKeyOf(shown.row).value_or(services::CounterKey{})] = {
      .bytes_sent = kKib, .send_rate = kKib};
  const auto cell = [&](NetworkColumn column) {
    return NetworkCellText(
        shown, column, {.status = services::CounterStatus::kCounting, .counters = &table}, words);
  };
  table.rates_known = false;
  EXPECT_EQ(cell(NetworkColumn::kSent), L"1 K");
  EXPECT_EQ(cell(NetworkColumn::kSendRate), L"");
  EXPECT_EQ(cell(NetworkColumn::kReceiveRate), L"");
  table.rates_known = true;
  EXPECT_EQ(cell(NetworkColumn::kSendRate), Filled(words.rate, L"1 K"));
  EXPECT_EQ(cell(NetworkColumn::kReceiveRate), Filled(words.rate, L"0 K"));
}

}  // namespace
}  // namespace qi::ui::test
