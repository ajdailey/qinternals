#include "qi/cli/network_output.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>

#include "format_text.h"
#include "qi/cli/cli_resource_ids.h"
#include "qi/cli/csv.h"

namespace qi::cli {
namespace {

using detail::FormatText;
using snapshot::Protocol;

// FILETIME units between 1601-01-01 and 1970-01-01, and per second.
constexpr std::uint64_t kUnixEpoch = 116444736000000000;
constexpr std::uint64_t kTicksPerSecond = 10000000;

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

[[nodiscard]] std::wstring PortText(std::uint16_t port, Protocol protocol,
                                    const NetworkNaming& naming) {
  if (!naming.numeric && naming.ports != nullptr) {
    if (const std::wstring* name = snapshot::FindPortName(*naming.ports, protocol, port)) {
      return *name;
    }
  }
  return std::to_wstring(port);
}

// The local end's naming: only remote addresses are looked up, so its address prints as numbers.
[[nodiscard]] NetworkNaming LocalNaming(const NetworkNaming& naming) noexcept {
  return {.names = nullptr, .ports = naming.ports, .numeric = naming.numeric};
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
          .and_then([&] { return load(IDS_NETWORK_NO_PROCESS, texts.no_process); })
          .and_then([&] { return load(IDS_NETWORK_EXITED, texts.exited); })
          .and_then([&] { return load(IDS_NETWORK_ANY, texts.any); })
          .and_then([&] { return LoadRun(IDS_PROTOCOL_TCP, texts.protocols, 0); })
          .and_then([&] { return LoadRun(IDS_TCP_CLOSED, texts.states, 1); });
  if (!loaded) {
    return std::unexpected(loaded.error());
  }
  return texts;
}

std::wstring NetworkProcessText(const snapshot::EndpointRow& row, const NetworkTexts& texts) {
  if (row.pid == 0) {
    return texts.no_process;
  }
  return row.owner_exited ? texts.exited : row.process_name;
}

std::wstring NetworkAddressText(const snapshot::IpAddress& address, const NetworkNaming& naming) {
  if (!naming.numeric && naming.names != nullptr) {
    const auto name = naming.names->find(address);
    if (name != naming.names->end() && name->second.outcome == enrich::NameOutcome::kNamed) {
      return name->second.name;
    }
  }
  return snapshot::AddressText(address);
}

std::wstring NetworkEndpointText(const snapshot::IpAddress& address, std::uint16_t port,
                                 Protocol protocol, const NetworkNaming& naming) {
  std::wstring host = NetworkAddressText(address, naming);
  if (address.ipv6 && host == snapshot::AddressText(address)) {
    host = L"[" + host + L"]";
  }
  return host + L":" + PortText(port, protocol, naming);
}

std::wstring FormatNetworkRow(const snapshot::EndpointRow& row, const NetworkNaming& naming,
                              const NetworkTexts& texts) {
  const std::wstring remote =
      IsUdp(row) ? texts.any
                 : NetworkEndpointText(row.remote_address, row.remote_port, row.protocol, naming);
  return FormatText(
      texts.line, NetworkProcessText(row, texts), row.pid,
      texts.protocols.at(static_cast<std::size_t>(snapshot::FamilyOf(row))),
      NetworkEndpointText(row.local_address, row.local_port, row.protocol, LocalNaming(naming)),
      remote, texts.states.at(static_cast<std::size_t>(row.state)), row.service);
}

std::wstring NetworkCsvRow(const snapshot::EndpointRow& row, const NetworkNaming& naming,
                           const NetworkTexts& texts) {
  const std::wstring remote_address =
      IsUdp(row) ? std::wstring() : NetworkAddressText(row.remote_address, naming);
  const std::wstring remote_port = IsUdp(row) ? std::wstring() : std::to_wstring(row.remote_port);
  return std::format(
      L"{},{},{},{},{},{},{},{},{},{}", CsvField(NetworkProcessText(row, texts)), row.pid,
      CsvField(texts.protocols.at(static_cast<std::size_t>(snapshot::FamilyOf(row)))),
      CsvField(NetworkAddressText(row.local_address, LocalNaming(naming))), row.local_port,
      CsvField(remote_address), remote_port,
      CsvField(texts.states.at(static_cast<std::size_t>(row.state))), CsvField(row.service),
      CreatedText(row.created));
}

std::wstring CreatedText(std::uint64_t created) {
  if (created < kUnixEpoch) {
    return {};
  }
  const std::chrono::sys_seconds time{
      std::chrono::seconds(static_cast<std::int64_t>((created - kUnixEpoch) / kTicksPerSecond))};
  return std::format(L"{:%Y-%m-%dT%H:%M:%SZ}", time);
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
