#include "qi/ui/network_cells.h"

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "qi/services/network_counters.h"
#include "qi/services/network_service.h"
#include "qi/services/network_text.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/network_columns.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/row_colors.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

using services::CounterCell;
using services::EndpointCounts;
using services::EndpointMark;
using snapshot::NetworkColumn;

// Loads `texts` from index `from` on, from consecutive ids starting at `first`.
void LoadRun(int first, std::span<std::wstring> texts, std::size_t from) {
  for (std::wstring& text : texts.subspan(from)) {
    text = Text(first++);
  }
}

template <typename Enum, std::size_t N>
[[nodiscard]] const std::wstring& Word(const std::array<std::wstring, N>& words, Enum value) {
  return words.at(static_cast<std::size_t>(value));
}

[[nodiscard]] bool IsUdp(const snapshot::EndpointRow& row) noexcept {
  return row.protocol == snapshot::Protocol::kUdp;
}

// A counter column's figure of `counts`.
[[nodiscard]] std::uint64_t FigureOf(const EndpointCounts& counts, NetworkColumn column) {
  switch (column) {
    case NetworkColumn::kSent:
      return counts.bytes_sent;
    case NetworkColumn::kReceived:
      return counts.bytes_received;
    case NetworkColumn::kSendRate:
      return counts.send_rate;
    case NetworkColumn::kReceiveRate:
      return counts.receive_rate;
    case NetworkColumn::kPacketsSent:
      return counts.packets_sent;
    case NetworkColumn::kPacketsReceived:
      return counts.packets_received;
    default:
      return 0;
  }
}

[[nodiscard]] std::wstring CounterText(const snapshot::EndpointRow& row, NetworkColumn column,
                                       const NetworkCellSource& source,
                                       const NetworkCellWords& words) {
  switch (services::CounterCellOf(row, source.status)) {
    case CounterCell::kBlank:
      return {};
    case CounterCell::kAdministrator:
      return words.administrator;
    case CounterCell::kUnavailable:
      return words.unavailable;
    case CounterCell::kCounts:
      break;
  }
  const std::optional<EndpointCounts> counts =
      source.counters != nullptr ? source.counters->Find(row) : std::nullopt;
  const std::uint64_t figure = FigureOf(counts.value_or(EndpointCounts{}), column);
  switch (column) {
    case NetworkColumn::kSendRate:
    case NetworkColumn::kReceiveRate:
      if (source.counters != nullptr && !source.counters->rates_known) {
        return {};
      }
      return Filled(words.rate, SizeText(figure, words.sizes));
    case NetworkColumn::kPacketsSent:
    case NetworkColumn::kPacketsReceived:
      return std::to_wstring(figure);
    default:
      return SizeText(figure, words.sizes);
  }
}

}  // namespace

NetworkCellWords NetworkCellWords::Load() {
  NetworkCellWords words;
  words.process = {.no_process = Text(IDS_ENDPOINT_NO_PROCESS),
                   .exited = Text(IDS_ENDPOINT_EXITED)};
  words.any = Text(IDS_ENDPOINT_ANY);
  LoadRun(IDS_ENDPOINT_TCP, words.protocols, 0);
  LoadRun(IDS_ENDPOINT_STATE_CLOSED, words.states,
          static_cast<std::size_t>(snapshot::TcpState::kClosed));
  LoadRun(IDS_ENDPOINT_MARK_NEW, words.marks, static_cast<std::size_t>(EndpointMark::kNew));
  words.administrator = Text(IDS_ENDPOINT_ADMINISTRATOR);
  words.unavailable = Text(IDS_ENDPOINT_UNAVAILABLE);
  words.sizes = SizeWords::Load();
  words.rate = Text(IDS_ENDPOINT_RATE);
  return words;
}

std::wstring NetworkCellText(const services::ShownEndpoint& shown, NetworkColumn column,
                             const NetworkCellSource& source, const NetworkCellWords& words) {
  const snapshot::EndpointRow& row = shown.row;
  switch (column) {
    case NetworkColumn::kProcess:
      return services::NetworkProcessText(row, words.process);
    case NetworkColumn::kPid:
      return std::to_wstring(row.pid);
    case NetworkColumn::kService:
      return row.service;
    case NetworkColumn::kProtocol:
      return Word(words.protocols, snapshot::FamilyOf(row));
    case NetworkColumn::kLocal:
      return services::NetworkEndpointText(row.local_address, row.local_port, row.protocol,
                                           services::LocalNaming(source.naming));
    case NetworkColumn::kRemote:
      return IsUdp(row) ? words.any
                        : services::NetworkEndpointText(row.remote_address, row.remote_port,
                                                        row.protocol, source.naming);
    case NetworkColumn::kState:
      return Word(words.states, row.state);
    case NetworkColumn::kCreated:
      return services::CreatedLocalText(row.created);
    case NetworkColumn::kSent:
    case NetworkColumn::kReceived:
    case NetworkColumn::kSendRate:
    case NetworkColumn::kReceiveRate:
    case NetworkColumn::kPacketsSent:
    case NetworkColumn::kPacketsReceived:
      return CounterText(row, column, source, words);
  }
  return {};
}

CellColors NetworkRowColors(EndpointMark mark, const Palette& palette) {
  switch (mark) {
    case EndpointMark::kNew:
      return ColorsOver(palette.added, palette);
    case EndpointMark::kChanged:
      return ColorsOver(palette.changed, palette);
    case EndpointMark::kClosed:
      return ColorsOver(palette.closed, palette);
    case EndpointMark::kNone:
      break;
  }
  return {.text = palette.text, .fill = palette.field};
}

std::wstring NetworkRowDescription(const services::ShownEndpoint& row,
                                   services::CounterStatus status, const NetworkCellWords& words) {
  std::wstring text = Word(words.marks, row.mark);
  std::wstring reason;
  switch (services::CounterCellOf(row.row, status)) {
    case CounterCell::kAdministrator:
      reason = words.administrator;
      break;
    case CounterCell::kUnavailable:
      reason = words.unavailable;
      break;
    case CounterCell::kBlank:
    case CounterCell::kCounts:
      break;
  }
  if (!reason.empty()) {
    text.append(text.empty() ? L"" : L", ").append(reason);
  }
  return text;
}

std::wstring NetworkRowCopy(const services::ShownEndpoint& row,
                            std::span<const NetworkColumn> columns, const NetworkCellSource& source,
                            const NetworkCellWords& words) {
  std::wstring text;
  bool first = true;
  for (const NetworkColumn column : columns) {
    text.append(std::exchange(first, false) ? L"" : L"\t")
        .append(NetworkCellText(row, column, source, words));
  }
  return text;
}

std::wstring NetworkAddressCopy(const snapshot::EndpointRow& row) {
  const services::NetworkNaming numbers{.names = nullptr, .ports = nullptr, .numeric = true};
  const bool local = IsUdp(row) || row.state == snapshot::TcpState::kListen;
  return local ? services::NetworkEndpointText(row.local_address, row.local_port, row.protocol,
                                               numbers)
               : services::NetworkEndpointText(row.remote_address, row.remote_port, row.protocol,
                                               numbers);
}

}  // namespace qi::ui
