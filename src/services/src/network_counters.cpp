#include "network_counters.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "event_rates.h"
#include "keyed_counters.h"
#include "qi/etw/kernel_network.h"
#include "qi/native/performance_clock.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/process_activity.h"

namespace qi::services {
namespace {

constexpr std::size_t kMappedPrefix = 10;  // ::ffff:a.b.c.d: ten zero bytes, then 0xFF 0xFF.
constexpr std::size_t kMappedV4 = 12;
constexpr std::size_t kIpv4Bytes = 4;
constexpr std::uint8_t kMappedMarker = 0xFF;

// `address` without its zone, an IPv4-mapped IPv6 address as its IPv4 address.
[[nodiscard]] snapshot::IpAddress Normalized(snapshot::IpAddress address) {
  address.scope_id = 0;
  const auto& bytes = address.bytes;
  const bool mapped = address.ipv6 &&
                      std::all_of(bytes.begin(), bytes.begin() + kMappedPrefix,
                                  [](std::uint8_t byte) { return byte == 0; }) &&
                      bytes.at(kMappedPrefix) == kMappedMarker &&
                      bytes.at(kMappedPrefix + 1) == kMappedMarker;
  if (mapped) {
    snapshot::IpAddress v4;
    std::copy_n(bytes.begin() + kMappedV4, kIpv4Bytes, v4.bytes.begin());
    return v4;
  }
  return address;
}

// The family alone: a UDP key's address.
[[nodiscard]] snapshot::IpAddress FamilyOnly(bool ipv6) {
  snapshot::IpAddress address;
  address.ipv6 = ipv6;
  return address;
}

[[nodiscard]] snapshot::IpAddress AddressOf(
    bool ipv6, const std::array<std::uint8_t, etw::kNetworkAddressBytes>& bytes) {
  snapshot::IpAddress address;
  address.ipv6 = ipv6;
  address.bytes = bytes;
  return Normalized(address);
}

// The byte totals and rates of EndpointCounts and TrafficCounts.
template <typename Counts>
[[nodiscard]] detail::FlowFields<Counts> SentAndReceived() {
  return {.out = &Counts::bytes_sent,
          .in = &Counts::bytes_received,
          .out_rate = &Counts::send_rate,
          .in_rate = &Counts::receive_rate};
}
[[nodiscard]] detail::FlowFields<snapshot::TrafficCounts> TrafficFields() {
  detail::FlowFields<snapshot::TrafficCounts> fields = SentAndReceived<snapshot::TrafficCounts>();
  fields.rated_from = &snapshot::TrafficCounts::rated_from;
  return fields;
}

}  // namespace

std::optional<CounterKey> CounterKeyOf(const snapshot::EndpointRow& row) {
  if (row.protocol == snapshot::Protocol::kUdp) {
    return CounterKey{.protocol = snapshot::Protocol::kUdp,
                      .local_address = FamilyOnly(row.local_address.ipv6),
                      .local_port = row.local_port,
                      .remote_address = FamilyOnly(row.local_address.ipv6),
                      .remote_port = 0,
                      .pid = row.pid};
  }
  if (row.state == snapshot::TcpState::kListen) {
    return std::nullopt;
  }
  return CounterKey{.protocol = snapshot::Protocol::kTcp,
                    .local_address = Normalized(row.local_address),
                    .local_port = row.local_port,
                    .remote_address = Normalized(row.remote_address),
                    .remote_port = row.remote_port,
                    .pid = 0};
}

std::optional<EndpointCounts> NetworkCounterTable::Find(const snapshot::EndpointRow& row) const {
  const std::optional<CounterKey> key = CounterKeyOf(row);
  if (!key) {
    return std::nullopt;
  }
  const auto found = counts.find(*key);
  if (found == counts.end()) {
    return std::nullopt;
  }
  return found->second;
}

namespace detail {

CounterKey CounterKeyOfEvent(const etw::NetworkEvent& event) {
  if (event.protocol == etw::NetworkProtocol::kUdp) {
    return CounterKey{.protocol = snapshot::Protocol::kUdp,
                      .local_address = FamilyOnly(event.ipv6),
                      .local_port = event.local_port,
                      .remote_address = FamilyOnly(event.ipv6),
                      .remote_port = 0,
                      .pid = event.pid};
  }
  return CounterKey{.protocol = snapshot::Protocol::kTcp,
                    .local_address = AddressOf(event.ipv6, event.local_address),
                    .local_port = event.local_port,
                    .remote_address = AddressOf(event.ipv6, event.remote_address),
                    .remote_port = event.remote_port,
                    .pid = 0};
}

bool CountsAsProcessTraffic(const etw::NetworkEvent& event) {
  return !snapshot::IsLoopback(AddressOf(event.ipv6, event.remote_address));
}

NetworkCounters::NetworkCounters(const native::PerformanceClock& clock)
    : interval_(clock),
      endpoints_(SentAndReceived<EndpointCounts>()),
      processes_(TrafficFields()) {}

void NetworkCounters::StartRates(std::int64_t now) {
  const std::scoped_lock lock(mutex_);
  interval_.Start(now);
}

void NetworkCounters::Add(const etw::NetworkEvent& event, std::int64_t timestamp) {
  const CounterKey key = CounterKeyOfEvent(event);
  const bool traffic = CountsAsProcessTraffic(event);
  const bool send = event.direction == etw::NetworkDirection::kSend;
  const ByteFlow bytes{.out = send ? event.size : 0U, .in = send ? 0U : event.size};
  const std::scoped_lock lock(mutex_);
  EndpointCounts& counts = endpoints_.Add(key, interval_, timestamp, bytes);
  (send ? counts.packets_sent : counts.packets_received) += event.size != 0 ? 1U : 0U;
  if (traffic) {
    processes_.Add(event.pid, interval_, timestamp, bytes);
  }
}

std::shared_ptr<const NetworkCounterTable> NetworkCounters::Publish(
    const native::PerformanceClock& now) {
  auto table = std::make_shared<NetworkCounterTable>();
  auto traffic = std::make_shared<snapshot::ProcessTraffic>();
  const std::scoped_lock lock(mutex_);
  interval_.Advance(now.counter);
  table->rates_known = interval_.known();
  table->counts = endpoints_.Publish(interval_, now);
  traffic->by_pid = processes_.Publish(interval_, now);
  traffic->published = now.system_time;
  traffic->rates_known = table->rates_known;
  table->traffic = std::move(traffic);
  return table;
}

}  // namespace detail
}  // namespace qi::services
