#include "network_counters.h"

#include <algorithm>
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
  snapshot::IpAddress local;
  local.ipv6 = event.ipv6;
  local.bytes = event.local_address;
  snapshot::IpAddress remote;
  remote.ipv6 = event.ipv6;
  remote.bytes = event.remote_address;
  return CounterKey{.protocol = snapshot::Protocol::kTcp,
                    .local_address = Normalized(local),
                    .local_port = event.local_port,
                    .remote_address = Normalized(remote),
                    .remote_port = event.remote_port,
                    .pid = 0};
}

void NetworkCounters::Add(const etw::NetworkEvent& event) {
  const CounterKey key = CounterKeyOfEvent(event);
  const std::scoped_lock lock(mutex_);
  Entry& entry = entries_[key];
  entry.last_added = ++added_;
  const std::uint64_t packet = event.size != 0 ? 1 : 0;
  if (event.direction == etw::NetworkDirection::kSend) {
    entry.counts.bytes_sent += event.size;
    entry.counts.packets_sent += packet;
  } else {
    entry.counts.bytes_received += event.size;
    entry.counts.packets_received += packet;
  }
}

std::shared_ptr<const NetworkCounterTable> NetworkCounters::Publish(
    std::chrono::steady_clock::time_point now) {
  auto table = std::make_shared<NetworkCounterTable>();
  const std::scoped_lock lock(mutex_);
  if (entries_.size() > kMaxCounterKeys) {
    std::vector<std::uint64_t> sequences;
    sequences.reserve(entries_.size());
    for (const auto& [key, entry] : entries_) {
      sequences.push_back(entry.last_added);
    }
    const auto cut =
        sequences.begin() + static_cast<std::ptrdiff_t>(entries_.size() - kMaxCounterKeys);
    std::nth_element(sequences.begin(), cut, sequences.end());
    const std::uint64_t oldest_kept = *cut;
    std::erase_if(entries_,
                  [oldest_kept](const auto& item) { return item.second.last_added < oldest_kept; });
  }
  const std::chrono::nanoseconds elapsed = now - published_;
  published_ = now;
  for (auto& [key, entry] : entries_) {
    EndpointCounts counts = entry.counts;
    counts.send_rate = Rate(counts.bytes_sent, entry.sent_before, elapsed);
    counts.receive_rate = Rate(counts.bytes_received, entry.received_before, elapsed);
    entry.sent_before = counts.bytes_sent;
    entry.received_before = counts.bytes_received;
    table->counts.emplace_hint(table->counts.end(), key, counts);
  }
  return table;
}

}  // namespace detail
}  // namespace qi::services
