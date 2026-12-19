#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshot.h"

namespace qi::cli {

// The words of qi network's output, from qi.exe's string table (cli_resource_ids.h).
struct NetworkTexts {
  std::wstring line;  // {0} process, {1} PID, {2} protocol, {3} local, {4} remote, {5} state,
                      // {6} service.
  std::wstring csv_header;
  std::wstring failed;        // {}: the error.
  std::wstring table_failed;  // {0} the table, {1} the error.
  std::wstring no_process;    // PID 0.
  std::wstring exited;        // A socket whose process has exited.
  std::wstring any;           // A UDP row's remote end.
  std::array<std::wstring, snapshot::kEndpointFamilyCount> protocols;  // By EndpointFamily.
  std::array<std::wstring, snapshot::kTcpStateCount> states;           // kNone's is empty.
};

// Every string of NetworkTexts from the running executable; fails with the first that cannot be
// read.
[[nodiscard]] Result<NetworkTexts> LoadNetworkTexts();

// How addresses and ports print: as names from `names` and `ports` where they hold one, as numbers
// with `numeric`. Null maps hold nothing.
struct NetworkNaming {
  const services::AddressNameMap* names = nullptr;
  const snapshot::PortNames* ports = nullptr;
  bool numeric = false;
};

// The process column: the name, or the words for PID 0 and for an exited owner.
[[nodiscard]] std::wstring NetworkProcessText(const snapshot::EndpointRow& row,
                                              const NetworkTexts& texts);
// An address: its name, else its numbers (snapshot::AddressText).
[[nodiscard]] std::wstring NetworkAddressText(const snapshot::IpAddress& address,
                                              const NetworkNaming& naming);
// address:port, the port as its service name where it has one; IPv6 numbers in brackets.
[[nodiscard]] std::wstring NetworkEndpointText(const snapshot::IpAddress& address,
                                               std::uint16_t port, snapshot::Protocol protocol,
                                               const NetworkNaming& naming);
// A row as text, through NetworkTexts::line. The local address prints as numbers; a UDP row's
// remote end is NetworkTexts::any.
[[nodiscard]] std::wstring FormatNetworkRow(const snapshot::EndpointRow& row,
                                            const NetworkNaming& naming, const NetworkTexts& texts);
// A row as CSV (CsvField): process, PID, protocol, local address, local port, remote address,
// remote port, state, service, created. The local address as numbers, ports in decimal; a UDP
// row's remote columns are empty.
[[nodiscard]] std::wstring NetworkCsvRow(const snapshot::EndpointRow& row,
                                         const NetworkNaming& naming, const NetworkTexts& texts);
// The socket's creation time as UTC, 2026-12-18T10:20:30Z; empty when unknown.
[[nodiscard]] std::wstring CreatedText(std::uint64_t created);
// A failed snapshot as a line, through NetworkTexts::failed.
[[nodiscard]] std::wstring NetworkFailure(std::wstring_view error, const NetworkTexts& texts);
// A table that could not be read, through NetworkTexts::table_failed.
[[nodiscard]] std::wstring NetworkTableFailure(const snapshot::FamilyFailure& failure,
                                               const NetworkTexts& texts);

}  // namespace qi::cli
