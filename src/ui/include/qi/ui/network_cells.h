#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <array>
#include <cstddef>
#include <span>
#include <string>

#include "qi/services/network_counters.h"
#include "qi/services/network_service.h"
#include "qi/services/network_text.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/network_columns.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/row_colors.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {

// The words of the Network tab's cells, loaded once from the string table. Each array is indexed by
// its enum; an entry for a value with no words (TcpState::kNone, EndpointMark::kNone) is empty.
struct NetworkCellWords {
  services::NetworkProcessWords process;
  std::wstring any;  // A UDP row's remote end.
  std::array<std::wstring, snapshot::kEndpointFamilyCount> protocols;
  std::array<std::wstring, snapshot::kTcpStateCount> states;
  std::array<std::wstring, 4> marks;  // By services::EndpointMark.
  std::wstring administrator;         // services::CounterCell::kAdministrator.
  std::wstring unavailable;           // services::CounterCell::kUnavailable.
  SizeWords sizes;
  std::wstring rate;  // {}: a size, per second.

  [[nodiscard]] static NetworkCellWords Load();
};

// One column of the Network tab: its header and its alignment (LVCFMT_*).
struct NetworkListColumn {
  snapshot::NetworkColumn column;
  int title;
  int format;
};
// Every column the tab offers, in NetworkColumn order.
inline constexpr std::array<NetworkListColumn, snapshot::kNetworkColumnCount> kNetworkColumns{{
    {.column = snapshot::NetworkColumn::kProcess,
     .title = IDS_ENDPOINT_COLUMN_PROCESS,
     .format = LVCFMT_LEFT},
    {.column = snapshot::NetworkColumn::kPid,
     .title = IDS_ENDPOINT_COLUMN_PID,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::NetworkColumn::kService,
     .title = IDS_ENDPOINT_COLUMN_SERVICE,
     .format = LVCFMT_LEFT},
    {.column = snapshot::NetworkColumn::kProtocol,
     .title = IDS_ENDPOINT_COLUMN_PROTOCOL,
     .format = LVCFMT_LEFT},
    {.column = snapshot::NetworkColumn::kLocal,
     .title = IDS_ENDPOINT_COLUMN_LOCAL,
     .format = LVCFMT_LEFT},
    {.column = snapshot::NetworkColumn::kRemote,
     .title = IDS_ENDPOINT_COLUMN_REMOTE,
     .format = LVCFMT_LEFT},
    {.column = snapshot::NetworkColumn::kState,
     .title = IDS_ENDPOINT_COLUMN_STATE,
     .format = LVCFMT_LEFT},
    {.column = snapshot::NetworkColumn::kSent,
     .title = IDS_ENDPOINT_COLUMN_SENT,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::NetworkColumn::kReceived,
     .title = IDS_ENDPOINT_COLUMN_RECEIVED,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::NetworkColumn::kCreated,
     .title = IDS_ENDPOINT_COLUMN_CREATED,
     .format = LVCFMT_LEFT},
    {.column = snapshot::NetworkColumn::kSendRate,
     .title = IDS_ENDPOINT_COLUMN_SEND_RATE,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::NetworkColumn::kReceiveRate,
     .title = IDS_ENDPOINT_COLUMN_RECEIVE_RATE,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::NetworkColumn::kPacketsSent,
     .title = IDS_ENDPOINT_COLUMN_PACKETS_SENT,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::NetworkColumn::kPacketsReceived,
     .title = IDS_ENDPOINT_COLUMN_PACKETS_RECEIVED,
     .format = LVCFMT_RIGHT},
}};
[[nodiscard]] inline const NetworkListColumn& ListColumnOf(snapshot::NetworkColumn column) {
  return kNetworkColumns.at(static_cast<std::size_t>(column));
}

// What a row's cells read beside the row: the names, the counters session's status and its counts.
struct NetworkCellSource {
  services::NetworkNaming naming{};
  services::CounterStatus status = services::CounterStatus::kOff;
  const services::NetworkCounterTable* counters = nullptr;  // Null: no counts yet.
};

// The text of `row` in `column`: the shared endpoint text (services::NetworkEndpointText and its
// neighbors), the local end's address as numbers, a UDP row's remote end as NetworkCellWords::any,
// a counter cell as services::CounterCellOf decides it (a byte count and a rate through SizeText, a
// packet count in decimal, 0 where the session counted nothing, a rate blank until rates are
// known), and the creation time in local time.
[[nodiscard]] std::wstring NetworkCellText(const services::ShownEndpoint& row,
                                           snapshot::NetworkColumn column,
                                           const NetworkCellSource& source,
                                           const NetworkCellWords& words);
// The colors of a row with `mark`: the palette's fill of the mark, else the list's, the text as
// ColorsOver gives it.
[[nodiscard]] CellColors NetworkRowColors(services::EndpointMark mark, const Palette& palette);
// The row's description: its mark's word, then why its counter cells hold no counts.
[[nodiscard]] std::wstring NetworkRowDescription(const services::ShownEndpoint& row,
                                                 services::CounterStatus status,
                                                 const NetworkCellWords& words);
// The row as `columns` show it, tab-separated: what Copy copies.
[[nodiscard]] std::wstring NetworkRowCopy(const services::ShownEndpoint& row,
                                          std::span<const snapshot::NetworkColumn> columns,
                                          const NetworkCellSource& source,
                                          const NetworkCellWords& words);
// The remote address and port as numbers, or the local ones for a listener and a UDP socket: what
// Copy Address copies.
[[nodiscard]] std::wstring NetworkAddressCopy(const snapshot::EndpointRow& row);

}  // namespace qi::ui
