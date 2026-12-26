#include "qi/cli/network_output.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>

#include "format_text.h"
#include "qi/cli/cli_resource_ids.h"
#include "qi/common/csv.h"
#include "qi/services/network_text.h"

namespace qi::cli {
namespace {

using detail::FormatText;
using snapshot::Protocol;

// Loads `texts` from consecutive ids starting at `first`, from index `from`.
[[nodiscard]] Result<void> LoadRun(std::uint16_t first, std::span<std::wstring> texts,
                                   std::size_t from) {
  std::uint16_t id = first;
  for (std::wstring& text : texts.subspan(from)) {
    if (Result<void> loaded = detail::LoadText(id++, text); !loaded) {
      return loaded;
    }
  }
  return {};
}

[[nodiscard]] bool IsUdp(const snapshot::EndpointRow& row) noexcept {
  return row.protocol == Protocol::kUdp;
}

}  // namespace

Result<NetworkTexts> LoadNetworkTexts() {
  NetworkTexts texts;
  const auto load = &detail::LoadText;
  Result<void> loaded =
      load(IDS_NETWORK_LINE, texts.line)
          .and_then([&] { return load(IDS_NETWORK_CSV_HEADER, texts.csv_header); })
          .and_then([&] { return load(IDS_NETWORK_FAILED, texts.failed); })
          .and_then([&] { return load(IDS_NETWORK_TABLE_FAILED, texts.table_failed); })
          .and_then([&] { return load(IDS_NETWORK_NO_PROCESS, texts.process.no_process); })
          .and_then([&] { return load(IDS_NETWORK_EXITED, texts.process.exited); })
          .and_then([&] { return load(IDS_NETWORK_ANY, texts.any); })
          .and_then([&] { return LoadRun(IDS_PROTOCOL_TCP, texts.protocols, 0); })
          .and_then([&] { return LoadRun(IDS_TCP_CLOSED, texts.states, 1); });
  if (!loaded) {
    return std::unexpected(loaded.error());
  }
  return texts;
}

std::wstring FormatNetworkRow(const snapshot::EndpointRow& row, const NetworkNaming& naming,
                              const NetworkTexts& texts) {
  const std::wstring remote = IsUdp(row)
                                  ? texts.any
                                  : services::NetworkEndpointText(
                                        row.remote_address, row.remote_port, row.protocol, naming);
  return FormatText(texts.line, services::NetworkProcessText(row, texts.process), row.pid,
                    texts.protocols.at(static_cast<std::size_t>(snapshot::FamilyOf(row))),
                    services::NetworkEndpointText(row.local_address, row.local_port, row.protocol,
                                                  services::LocalNaming(naming)),
                    remote, texts.states.at(static_cast<std::size_t>(row.state)), row.service);
}

std::wstring NetworkCsvRow(const snapshot::EndpointRow& row, const NetworkNaming& naming,
                           const NetworkTexts& texts) {
  const std::wstring remote_address =
      IsUdp(row) ? std::wstring() : snapshot::AddressText(row.remote_address);
  const std::wstring remote_name =
      IsUdp(row) ? std::wstring() : services::NetworkNameText(row.remote_address, naming);
  const std::wstring remote_port = IsUdp(row) ? std::wstring() : std::to_wstring(row.remote_port);
  return std::format(
      L"{},{},{},{},{},{},{},{},{},{},{}",
      CsvField(services::NetworkProcessText(row, texts.process)), row.pid,
      CsvField(texts.protocols.at(static_cast<std::size_t>(snapshot::FamilyOf(row)))),
      CsvField(snapshot::AddressText(row.local_address)), row.local_port, CsvField(remote_address),
      remote_port, CsvField(texts.states.at(static_cast<std::size_t>(row.state))),
      CsvField(row.service), services::CreatedText(row.created), CsvField(remote_name));
}

std::wstring NetworkFailure(std::wstring_view error, const NetworkTexts& texts) {
  return FormatText(texts.failed, error);
}

std::wstring NetworkTableFailure(const snapshot::FamilyFailure& failure,
                                 const NetworkTexts& texts) {
  return FormatText(texts.table_failed,
                    texts.protocols.at(static_cast<std::size_t>(failure.family)),
                    failure.error.ToString());
}

}  // namespace qi::cli
