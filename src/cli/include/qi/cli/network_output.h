#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/services/network_service.h"
#include "qi/services/network_text.h"
#include "qi/snapshot/endpoint_snapshot.h"

namespace qi::cli {

// The words of qi network's output, from qi.exe's string table (cli_resource_ids.h).
struct NetworkTexts {
  std::wstring line;  // {0} process, {1} PID, {2} protocol, {3} local, {4} remote, {5} state,
                      // {6} service.
  std::wstring csv_header;
  std::wstring failed;        // {}: the error.
  std::wstring table_failed;  // {0} the table, {1} the error.
  services::NetworkProcessWords process;
  std::wstring any;                                                    // A UDP row's remote end.
  std::array<std::wstring, snapshot::kEndpointFamilyCount> protocols;  // By EndpointFamily.
  std::array<std::wstring, snapshot::kTcpStateCount> states;           // kNone's is empty.
};

// Every string of NetworkTexts from the running executable; fails with the first that cannot be
// read.
[[nodiscard]] Result<NetworkTexts> LoadNetworkTexts();

// The address, endpoint, process and creation-time text are services::NetworkEndpointText and its
// neighbors (network_text.h), which the Network tab shares.
using services::NetworkNaming;

// A row as text, through NetworkTexts::line. Only the remote address has its name beside it; a UDP
// row's remote end is NetworkTexts::any.
[[nodiscard]] std::wstring FormatNetworkRow(const snapshot::EndpointRow& row,
                                            const NetworkNaming& naming, const NetworkTexts& texts);
// A row as CSV (CsvField): process, PID, protocol, local address, local port, remote address,
// remote port, state, service, created, remote name. The addresses as numbers, ports in decimal; a
// UDP row's remote columns are empty.
[[nodiscard]] std::wstring NetworkCsvRow(const snapshot::EndpointRow& row,
                                         const NetworkNaming& naming, const NetworkTexts& texts);
// A failed snapshot as a line, through NetworkTexts::failed.
[[nodiscard]] std::wstring NetworkFailure(std::wstring_view error, const NetworkTexts& texts);
// A table that could not be read, through NetworkTexts::table_failed.
[[nodiscard]] std::wstring NetworkTableFailure(const snapshot::FamilyFailure& failure,
                                               const NetworkTexts& texts);

}  // namespace qi::cli
