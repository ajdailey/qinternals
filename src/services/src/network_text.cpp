#include "qi/services/network_text.h"

#include <chrono>
#include <cstdint>
#include <format>
#include <string>

#include "qi/enrich/address_name.h"
#include "qi/native/system_info.h"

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

// `time` as 2026-12-18 11:20:30; empty when the conversion failed (every field zero).
[[nodiscard]] std::wstring LocalText(const native::LocalTime& time) {
  if (time.year == 0) {
    return {};
  }
  return std::format(L"{:04}-{:02}-{:02} {:02}:{:02}:{:02}", time.year, time.month, time.day,
                     time.hour, time.minute, time.second);
}

}  // namespace

std::wstring NetworkProcessText(const snapshot::EndpointRow& row,
                                const NetworkProcessWords& words) {
  if (row.pid == 0) {
    return words.no_process;
  }
  return row.owner_exited ? words.exited : row.process_name;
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
                                 snapshot::Protocol protocol, const NetworkNaming& naming) {
  std::wstring host = NetworkAddressText(address, naming);
  if (address.ipv6 && host == snapshot::AddressText(address)) {
    host = L"[" + host + L"]";
  }
  return host + L":" + PortText(port, protocol, naming);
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
  return created < kUnixEpoch ? std::wstring() : LocalText(native::LocalTimeAt(created));
}

std::wstring CreatedLocalText(std::uint64_t created, std::int32_t bias_minutes) {
  return created < kUnixEpoch
             ? std::wstring()
             : LocalText(native::LocalTimeAt(created, native::FixedZone{bias_minutes}));
}

CounterCell CounterCellOf(const snapshot::EndpointRow& row, CounterStatus status) {
  if (!CounterKeyOf(row)) {
    return CounterCell::kBlank;
  }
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
