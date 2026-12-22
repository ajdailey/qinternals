// The Network tab tests' fixture: SearchTabTest with the Network page, its rows by local port, the
// text and fill of a cell, a bounded wait for rows the list shows, and a status part's text width.

#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qi/controllers/network_controller.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/network_columns.h"
#include "qi/ui/main_window.h"
#include "qi/ui/network_page.h"
#include "search_tab_fixture.h"

namespace qi::ui::test {

inline constexpr std::chrono::milliseconds kNetworkInterval{
    500};  // View > Update Interval's least.

class NetworkTabTest : public SearchTabTest {
 protected:
  [[nodiscard]] NetworkPage& network_page() { return app().window().network_page(); }
  [[nodiscard]] const controllers::NetworkState& network_state() { return app().network().state(); }
  // Selects the Network tab at the least update interval and pumps until it shows rows.
  void ShowNetwork() {
    app().processes().SetInterval(kNetworkInterval);
    SendCommand(static_cast<int>(CommandId::kTab5));
    ASSERT_TRUE(Pump([this] { return network_page().rows() != nullptr; }));
  }
  // Pumps until the rows shown satisfy `shown`, checked after each message (PumpEach); false past
  // the bound.
  [[nodiscard]] bool RowsShow(const std::function<bool(const services::NetworkRows&)>& shown) {
    return PumpEach([this, &shown] {
      const std::shared_ptr<const services::NetworkRows>& rows = network_page().rows();
      return rows && shown(*rows);
    });
  }
  // The display row of this process's TCP listener on `port`; -1 when absent.
  [[nodiscard]] int ListenerRow(std::uint16_t port) {
    const std::shared_ptr<const services::NetworkRows>& rows = network_page().rows();
    for (std::size_t i = 0; rows && i < rows->rows.size(); ++i) {
      const snapshot::EndpointRow& row = rows->rows.at(i).row;
      if (row.pid == GetCurrentProcessId() && row.protocol == snapshot::Protocol::kTcp &&
          row.state == snapshot::TcpState::kListen && row.local_port == port) {
        return static_cast<int>(i);
      }
    }
    return -1;
  }
  // The mark of ListenerRow(port); nullopt when absent.
  [[nodiscard]] std::optional<services::EndpointMark> ListenerMark(std::uint16_t port) {
    const int row = ListenerRow(port);
    return row < 0
               ? std::nullopt
               : std::optional(network_page().rows()->rows.at(static_cast<std::size_t>(row)).mark);
  }
  // The fill of `column` of display row `row` in `captured`, inside the cell's text margin.
  [[nodiscard]] COLORREF NetworkFill(const CapturedWindow& captured, int row,
                                     snapshot::NetworkColumn column) {
    const HWND list = network_page().list();
    static_cast<void>(ListView_EnsureVisible(list, row, FALSE));
    RECT cell{.left = LVIR_LABEL,
              .top = network_page().columns().IndexOf(column),
              .right = 0,
              .bottom = 0};
    static_cast<void>(SendMessageW(list, LVM_GETSUBITEMRECT, static_cast<WPARAM>(row),
                                   std::bit_cast<LPARAM>(&cell)));
    POINT at{.x = cell.left + 2, .y = cell.top + 2};
    static_cast<void>(ClientToScreen(list, &at));
    return captured.At(at);
  }
  // A header click, as the list reports it to its parent.
  void ClickNetworkHeader(snapshot::NetworkColumn column) {
    const HWND list = network_page().list();
    NMLISTVIEW click{};
    click.hdr = {.hwndFrom = list,
                 .idFrom = static_cast<UINT_PTR>(GetDlgCtrlID(list)),
                 .code = static_cast<UINT>(LVN_COLUMNCLICK)};
    click.iItem = -1;
    click.iSubItem = network_page().columns().IndexOf(column);
    static_cast<void>(SendMessageW(network_page().hwnd(), WM_NOTIFY,
                                   static_cast<WPARAM>(click.hdr.idFrom),
                                   std::bit_cast<LPARAM>(&click)));
  }
};

// The width of `part`'s text in its font.
[[nodiscard]] inline int PartTextWidth(HWND part) {
  const int length = GetWindowTextLengthW(part);
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  text.resize(static_cast<std::size_t>(GetWindowTextW(part, text.data(), length + 1)));
  SIZE size{};
  const wil::unique_hdc_window dc = wil::GetDC(part);
  if (dc) {
    const auto selected =
        wil::SelectObject(dc.get(), std::bit_cast<HFONT>(SendMessageW(part, WM_GETFONT, 0, 0)));
    static_cast<void>(
        GetTextExtentPoint32W(dc.get(), text.c_str(), static_cast<int>(text.size()), &size));
  }
  return size.cx;
}

// `count` IPv4 TCP loopback listeners of this process.
[[nodiscard]] inline std::vector<native::testing::LoopbackSocket> Listeners(std::size_t count) {
  std::vector<native::testing::LoopbackSocket> listeners;
  for (std::size_t i = 0; i < count; ++i) {
    Result<native::testing::LoopbackSocket> listener =
        native::testing::LoopbackSocket::Listen(false);
    EXPECT_TRUE(listener.has_value()) << "listener " << i;
    if (!listener) {
      break;
    }
    listeners.push_back(*std::move(listener));
  }
  return listeners;
}

}  // namespace qi::ui::test
