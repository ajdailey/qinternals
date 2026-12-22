#include "network_counters.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "qi/etw/kernel_network.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/process_traffic.h"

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

[[nodiscard]] std::uint64_t Rate(std::uint64_t now, std::uint64_t before,
                                 std::chrono::nanoseconds elapsed) {
  if (elapsed.count() <= 0 || now < before) {
    return 0;
  }
  const std::chrono::duration<double> seconds = elapsed;
  return static_cast<std::uint64_t>(static_cast<double>(now - before) / seconds.count());
}

[[nodiscard]] snapshot::IpAddress AddressOf(
    bool ipv6, const std::array<std::uint8_t, etw::kNetworkAddressBytes>& bytes) {
  snapshot::IpAddress address;
  address.ipv6 = ipv6;
  address.bytes = bytes;
  return Normalized(address);
}

// Drops the entries of `entries` counted least recently, past kMaxCounterKeys.
template <typename Map>
void DropLeastRecent(Map& entries) {
  if (entries.size() <= detail::kMaxCounterKeys) {
    return;
  }
  std::vector<std::uint64_t> sequences;
  sequences.reserve(entries.size());
  for (const auto& [key, entry] : entries) {
    sequences.push_back(entry.last_added);
  }
  const auto cut =
      sequences.begin() + static_cast<std::ptrdiff_t>(entries.size() - detail::kMaxCounterKeys);
  std::nth_element(sequences.begin(), cut, sequences.end());
  const std::uint64_t oldest_kept = *cut;
  std::erase_if(entries,
                [oldest_kept](const auto& item) { return item.second.last_added < oldest_kept; });
}

// Adds `event`'s bytes, and its packet where `Counts` has packets, to `entry`.
template <typename Entry>
void AddTo(Entry& entry, const etw::NetworkEvent& event, std::uint64_t sequence) {
  entry.last_added = sequence;
  const bool send = event.direction == etw::NetworkDirection::kSend;
  (send ? entry.counts.bytes_sent : entry.counts.bytes_received) += event.size;
  if constexpr (requires { entry.counts.packets_sent; }) {
    const std::uint64_t packet = event.size != 0 ? 1 : 0;
    (send ? entry.counts.packets_sent : entry.counts.packets_received) += packet;
  }
}

// `entry`'s counts with the rates since the previous Publish, which becomes this one.
template <typename Entry>
[[nodiscard]] auto Published(Entry& entry, std::chrono::nanoseconds elapsed) {
  auto counts = entry.counts;
  counts.send_rate = Rate(counts.bytes_sent, entry.sent_before, elapsed);
  counts.receive_rate = Rate(counts.bytes_received, entry.received_before, elapsed);
  entry.sent_before = counts.bytes_sent;
  entry.received_before = counts.bytes_received;
  return counts;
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

void NetworkCounters::Add(const etw::NetworkEvent& event) {
  const CounterKey key = CounterKeyOfEvent(event);
  const bool traffic = CountsAsProcessTraffic(event);
  const std::scoped_lock lock(mutex_);
  const std::uint64_t sequence = ++added_;
  AddTo(entries_[key], event, sequence);
  if (traffic) {
    AddTo(processes_[event.pid], event, sequence);
  }
}

std::shared_ptr<const NetworkCounterTable> NetworkCounters::Publish(
    std::chrono::steady_clock::time_point now) {
  auto table = std::make_shared<NetworkCounterTable>();
  auto traffic = std::make_shared<snapshot::ProcessTraffic>();
  const std::scoped_lock lock(mutex_);
  DropLeastRecent(entries_);
  DropLeastRecent(processes_);
  const std::chrono::nanoseconds elapsed = now - published_;
  published_ = now;
  for (auto& [key, entry] : entries_) {
    table->counts.emplace_hint(table->counts.end(), key, Published(entry, elapsed));
  }
  for (auto& [pid, entry] : processes_) {
    traffic->by_pid.emplace_hint(traffic->by_pid.end(), pid, Published(entry, elapsed));
  }
  table->traffic = std::move(traffic);
  return table;
}

}  // namespace detail
}  // namespace qi::services
