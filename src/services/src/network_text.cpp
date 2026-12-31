#include "qi/services/network_text.h"

#include <chrono>
#include <cstdint>
#include <format>
#include <string>

#include "qi/enrich/address_name.h"
#include "qi/services/time_text.h"

namespace qi::services {
namespace {

// FILETIME units between 1601-01-01 and 1970-01-01, and per second.
constexpr std::uint64_t kUnixEpoch = 116444736000000000;
constexpr std::uint64_t kTicksPerSecond = 10000000;

[[nodiscard]] std::wstring PortText(std::uint16_t port, snapshot::Protocol protocol,
                                    const NetworkNaming& naming) {
  if (!naming.numeric && naming.ports != nullptr) {
    if (const std::wstring* name = snapshot::FindPortName(*naming.ports, protocol, port)) {
      return *name;
    }
  }
  return std::to_wstring(port);
}

}  // namespace

std::wstring NetworkProcessText(const snapshot::EndpointRow& row,
                                const NetworkProcessWords& words) {
  if (row.pid == 0) {
    return words.no_process;
  }
  return row.owner_exited ? words.exited : row.process_name;
}

std::wstring NetworkNameText(const snapshot::IpAddress& address, const NetworkNaming& naming) {
  if (!naming.numeric && naming.names != nullptr) {
    const auto name = naming.names->find(address);
    if (name != naming.names->end() && name->second.outcome == enrich::NameOutcome::kNamed) {
      return name->second.name;
    }
  }
  return {};
}

std::wstring NetworkEndpointText(const snapshot::IpAddress& address, std::uint16_t port,
                                 snapshot::Protocol protocol, const NetworkNaming& naming) {
  std::wstring text = snapshot::AddressText(address);
  if (address.ipv6) {
    text = L"[" + text + L"]";
  }
  text.append(L":").append(PortText(port, protocol, naming));
  if (const std::wstring name = NetworkNameText(address, naming); !name.empty()) {
    text.append(L" (").append(name).append(L")");
  }
  return text;
}

NetworkNaming LocalNaming(const NetworkNaming& naming) noexcept {
  return {.names = nullptr, .ports = naming.ports, .numeric = naming.numeric};
}

std::wstring CreatedText(std::uint64_t created) {
  if (created < kUnixEpoch) {
    return {};
  }
  const std::chrono::sys_seconds time{
      std::chrono::seconds(static_cast<std::int64_t>((created - kUnixEpoch) / kTicksPerSecond))};
  return std::format(L"{:%Y-%m-%dT%H:%M:%SZ}", time);
}

std::wstring CreatedLocalText(std::uint64_t created) {
  return created < kUnixEpoch ? std::wstring() : LocalTimeText(created);
}

CounterCell CounterCellOf(const snapshot::EndpointRow& row, CounterStatus status) {
  return CounterKeyOf(row) ? CounterCellOf(status) : CounterCell::kBlank;
}

CounterCell CounterCellOf(CounterStatus status) {
  switch (status) {
    case CounterStatus::kAdministrator:
      return CounterCell::kAdministrator;
    case CounterStatus::kUnavailable:
      return CounterCell::kUnavailable;
    case CounterStatus::kCounting:
      return CounterCell::kCounts;
    case CounterStatus::kOff:
    case CounterStatus::kStarting:
      break;
  }
  return CounterCell::kBlank;
}

}  // namespace qi::services
