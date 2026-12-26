// NetworkCounters over Kernel-Network payloads built and decoded as the session's consumer
// decodes them: per-key sums over more events than the session's buffers hold, packets that
// leave out zero-size events, one TCP connection's counts under its ESTABLISHED and TIME_WAIT rows,
// a UDP socket bound to any address, an IPv4-mapped row, rates over the last interval of event time
// and unknown before it, the key limit, and the per-PID sums of the Processes tab's Network column,
// loopback left out.

#include "network_counters.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "event_rates.h"
#include "kernel_network_payloads.h"
#include "keyed_counters.h"
#include "qi/common/expected.h"
#include "qi/etw/kernel_network.h"
#include "qi/native/performance_clock.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/process_activity.h"

namespace qi::services {
namespace {

namespace payloads = etw::test_payloads;
using detail::NetworkCounters;
using std::chrono::milliseconds;

constexpr std::uint32_t kClientPid = 4100;
constexpr std::uint32_t kServerPid = 4200;
constexpr std::uint16_t kClientPort = 50001;
constexpr std::uint16_t kServerPort = 50002;
constexpr std::uint8_t kLoopbackNet = 127;
// More events than 38 buffers of 64 KB hold at the 36-byte IPv4 payload.
constexpr std::size_t kEvents = 100'000;
constexpr std::uint32_t kChunk = 1460;
constexpr std::size_t kZeroEvery = 16;  // Every 16th receive carries 0 bytes.
constexpr std::array<std::uint8_t, etw::kNetworkAddressBytes> kBroadcast{0xFF, 0xFF, 0xFF, 0xFF};
constexpr std::uint8_t kMappedMarker = 0xFF;
constexpr std::uint32_t kZone = 3;
constexpr native::PerformanceClock kClock{
    .frequency = 10'000'000, .counter = 5'000'000'000, .system_time = 134'000'000'000'000'000};
constexpr std::int64_t kStart = kClock.counter;
constexpr milliseconds kHalfSecond{500};

// The counter value `after` kStart.
[[nodiscard]] constexpr std::int64_t At(milliseconds after) {
  constexpr std::int64_t kPerSecond = 1000;
  return kStart + (after.count() * kClock.frequency / kPerSecond);
}

// kClock at `counter`; its ticks are FILETIME's.
[[nodiscard]] native::PerformanceClock ClockAt(std::int64_t counter) {
  return {.frequency = kClock.frequency,
          .counter = counter,
          .system_time = kClock.system_time + static_cast<std::uint64_t>(counter - kStart)};
}

// The rate of `pid`, whatever process has it.
[[nodiscard]] std::optional<std::uint64_t> RateOf(const snapshot::ProcessTraffic& traffic,
                                                  std::uint32_t pid) {
  return traffic.RateOf({.pid = pid, .create_time = 0});
}

[[nodiscard]] std::array<std::uint8_t, etw::kNetworkAddressBytes> Loopback(bool ipv6) {
  std::array<std::uint8_t, etw::kNetworkAddressBytes> address{};
  if (ipv6) {
    address.back() = 1;
  } else {
    address = {kLoopbackNet, 0, 0, 1};
  }
  return address;
}

// Another host: 192.0.2.1 or 2001:db8::1 (documentation ranges).
[[nodiscard]] std::array<std::uint8_t, etw::kNetworkAddressBytes> Remote(bool ipv6) {
  constexpr std::uint8_t kTestNet1 = 192;
  constexpr std::uint8_t kTestNet2 = 2;
  constexpr std::uint8_t kDocumentation1 = 0x20;
  constexpr std::uint8_t kDocumentation2 = 0x01;
  constexpr std::uint8_t kDocumentation3 = 0x0D;
  constexpr std::uint8_t kDocumentation4 = 0xB8;
  std::array<std::uint8_t, etw::kNetworkAddressBytes> address{};
  if (ipv6) {
    address = {kDocumentation1, kDocumentation2, kDocumentation3, kDocumentation4};
    address.back() = 1;
  } else {
    address = {kTestNet1, 0, kTestNet2, 1};
  }
  return address;
}

[[nodiscard]] snapshot::IpAddress LoopbackAddress(bool ipv6) {
  snapshot::IpAddress address;
  address.ipv6 = ipv6;
  address.bytes = Loopback(ipv6);
  return address;
}

// Builds event `id`'s payload with `wire` and decodes it as the consumer does.
[[nodiscard]] etw::NetworkEvent Decoded(std::uint16_t id, const payloads::WireFields& wire) {
  const std::vector<std::byte> payload = payloads::Payload(id, wire);
  const Result<std::optional<etw::NetworkEvent>> decoded = etw::KernelNetworkDecoder::Decode(
      id, payloads::ManifestLayout(id), payload, payloads::kPointerBytes);
  EXPECT_TRUE(decoded.has_value() && decoded->has_value());
  return decoded && *decoded ? **decoded : etw::NetworkEvent{};
}

// A TCP event of the client (its own end first in the payload, as TCP events carry it), on
// loopback or with another host.
[[nodiscard]] etw::NetworkEvent ClientTcp(std::uint16_t id, std::uint32_t size,
                                          bool loopback = true) {
  const bool ipv6 = payloads::IsIpv6(id);
  return Decoded(id, {.pid = kClientPid,
                      .size = size,
                      .daddr = loopback ? Loopback(ipv6) : Remote(ipv6),
                      .saddr = loopback ? Loopback(ipv6) : Remote(ipv6),
                      .dport = kServerPort,
                      .sport = kClientPort});
}

// The counts of `row` in `table`; all zero when it has none.
[[nodiscard]] EndpointCounts CountsOf(const NetworkCounterTable& table,
                                      const snapshot::EndpointRow& row) {
  return table.Find(row).value_or(EndpointCounts{});
}

[[nodiscard]] snapshot::EndpointRow TcpRow(bool ipv6, snapshot::TcpState state, std::uint32_t pid) {
  snapshot::EndpointRow row;
  row.protocol = snapshot::Protocol::kTcp;
  row.local_address = LoopbackAddress(ipv6);
  row.local_port = kClientPort;
  row.remote_address = LoopbackAddress(ipv6);
  row.remote_port = kServerPort;
  row.state = state;
  row.pid = pid;
  return row;
}

struct UdpSocket {
  bool ipv6 = false;
  std::uint16_t port = 0;
  std::uint32_t pid = 0;
};

// The row of a UDP socket bound to any address.
[[nodiscard]] snapshot::EndpointRow UdpRow(const UdpSocket& socket) {
  snapshot::EndpointRow row;
  row.protocol = snapshot::Protocol::kUdp;
  row.local_address.ipv6 = socket.ipv6;
  row.local_port = socket.port;
  row.pid = socket.pid;
  return row;
}

TEST(NetworkCountersTest, ManyEventsSumPerKeyAndPacketsLeaveOutZeroSizes) {
  NetworkCounters counters(kClock);
  std::uint64_t sent = 0;
  std::uint64_t received = 0;
  std::uint64_t received_packets = 0;
  for (std::size_t i = 0; i < kEvents; ++i) {
    const bool ipv6 = i % 2 == 1;
    if (i % 4 < 2) {
      counters.Add(ClientTcp(ipv6 ? payloads::kTcpSend6 : payloads::kTcpSend4, kChunk), kStart);
      sent += ipv6 ? 0 : kChunk;
    } else {
      const std::uint32_t size = i % kZeroEvery == 2 ? 0 : kChunk;
      counters.Add(ClientTcp(ipv6 ? payloads::kTcpReceive6 : payloads::kTcpReceive4, size), kStart);
      if (!ipv6) {
        received += size;
        received_packets += size != 0 ? 1 : 0;
      }
    }
  }
  const auto table = counters.Publish(ClockAt(kStart));
  const EndpointCounts v4 =
      CountsOf(*table, TcpRow(false, snapshot::TcpState::kEstablished, kClientPid));
  EXPECT_EQ(v4.bytes_sent, sent);
  EXPECT_EQ(v4.packets_sent, kEvents / 4);
  EXPECT_EQ(v4.bytes_received, received);
  EXPECT_EQ(v4.packets_received, received_packets);
  EXPECT_LT(v4.packets_received, kEvents / 4);
  const EndpointCounts v6 =
      CountsOf(*table, TcpRow(true, snapshot::TcpState::kEstablished, kClientPid));
  EXPECT_EQ(v6.packets_sent, kEvents / 4);
  EXPECT_EQ(table->counts.size(), 2U);
}

TEST(NetworkCountersTest, AConnectionKeepsItsCountsInTimeWait) {
  NetworkCounters counters(kClock);
  counters.Add(ClientTcp(payloads::kTcpSend4, kChunk), kStart);
  const auto table = counters.Publish(ClockAt(kStart));
  const auto established = table->Find(TcpRow(false, snapshot::TcpState::kEstablished, kClientPid));
  const auto time_wait = table->Find(TcpRow(false, snapshot::TcpState::kTimeWait, 0));
  EXPECT_TRUE(established.has_value());
  EXPECT_EQ(established, time_wait);
  snapshot::EndpointRow listener = TcpRow(false, snapshot::TcpState::kListen, kClientPid);
  EXPECT_FALSE(table->Find(listener).has_value());
}

TEST(NetworkCountersTest, AUdpSocketCountsUnderItsPortAndPid) {
  NetworkCounters counters(kClock);
  // The server receives on 127.0.0.1:50002 from the client: its end is daddr.
  counters.Add(Decoded(payloads::kUdpReceive4, {.pid = kServerPid,
                                                .size = kChunk,
                                                .daddr = Loopback(false),
                                                .saddr = Loopback(false),
                                                .dport = kServerPort,
                                                .sport = kClientPort}),
               kStart);
  // And on the broadcast address, still its port.
  counters.Add(Decoded(payloads::kUdpReceive4, {.pid = kServerPid,
                                                .size = kChunk,
                                                .daddr = kBroadcast,
                                                .saddr = Loopback(false),
                                                .dport = kServerPort,
                                                .sport = kClientPort}),
               kStart);
  // It answers from its port.
  counters.Add(Decoded(payloads::kUdpSend4, {.pid = kServerPid,
                                             .size = kChunk,
                                             .daddr = Loopback(false),
                                             .saddr = Loopback(false),
                                             .dport = kClientPort,
                                             .sport = kServerPort}),
               kStart);
  const auto table = counters.Publish(ClockAt(kStart));
  const EndpointCounts server =
      CountsOf(*table, UdpRow({.ipv6 = false, .port = kServerPort, .pid = kServerPid}));
  EXPECT_EQ(server.bytes_received, 2 * kChunk);
  EXPECT_EQ(server.bytes_sent, kChunk);
  EXPECT_FALSE(
      table->Find(UdpRow({.ipv6 = false, .port = kClientPort, .pid = kServerPid})).has_value());
  EXPECT_FALSE(
      table->Find(UdpRow({.ipv6 = false, .port = kServerPort, .pid = kClientPid})).has_value());
  EXPECT_FALSE(
      table->Find(UdpRow({.ipv6 = true, .port = kServerPort, .pid = kServerPid})).has_value());
}

TEST(NetworkCountersTest, AnIpv4MappedRowFindsTheIpv4Counts) {
  constexpr std::size_t kMarker = 10;
  NetworkCounters counters(kClock);
  counters.Add(ClientTcp(payloads::kTcpSend4, kChunk), kStart);
  const auto table = counters.Publish(ClockAt(kStart));
  snapshot::EndpointRow row = TcpRow(true, snapshot::TcpState::kEstablished, kClientPid);
  for (snapshot::IpAddress* address : {&row.local_address, &row.remote_address}) {
    address->bytes = {};
    address->bytes.at(kMarker) = kMappedMarker;
    address->bytes.at(kMarker + 1) = kMappedMarker;
    address->bytes.at(kMarker + 2) = kLoopbackNet;
    address->bytes.back() = 1;
    address->scope_id = kZone;
  }
  EXPECT_EQ(CountsOf(*table, row).bytes_sent, kChunk);
}

TEST(NetworkCountersTest, RatesCoverTheLastIntervalOfEventTime) {
  NetworkCounters counters(kClock);
  counters.Add(ClientTcp(payloads::kTcpSend4, kChunk), kStart);
  counters.Add(ClientTcp(payloads::kTcpReceive4, 2 * kChunk), kStart);
  const auto first = counters.Publish(ClockAt(At(detail::kLateEventWait + kHalfSecond)));
  const auto row = TcpRow(false, snapshot::TcpState::kEstablished, kClientPid);
  EXPECT_EQ(CountsOf(*first, row).send_rate, 2 * kChunk);
  EXPECT_EQ(CountsOf(*first, row).receive_rate, 4 * kChunk);
  const auto second = counters.Publish(ClockAt(At(detail::kLateEventWait + (3 * kHalfSecond))));
  EXPECT_EQ(CountsOf(*second, row).send_rate, 0U);
  EXPECT_EQ(CountsOf(*second, row).bytes_sent, kChunk);
}

// Until the first interval has ended, the totals are there and the rates are not known.
TEST(NetworkCountersTest, TotalsAreImmediateAndRatesWaitForLateEvents) {
  constexpr std::uint64_t kSlicesASecond = 10;
  NetworkCounters counters(kClock);
  counters.StartRates(At(2 * detail::kRateSlice));
  counters.Add(ClientTcp(payloads::kTcpSend4, kChunk, false), At(detail::kRateSlice));
  counters.Add(ClientTcp(payloads::kTcpSend4, kChunk, false), At(2 * detail::kRateSlice));
  const auto early = counters.Publish(ClockAt(At(detail::kLateEventWait)));
  EXPECT_FALSE(early->rates_known);
  EXPECT_FALSE(early->traffic->rates_known);
  EXPECT_EQ(early->traffic->by_pid.at(kClientPid).bytes_sent, 2 * kChunk);
  EXPECT_EQ(RateOf(*early->traffic, kClientPid), 0U);
  const auto first =
      counters.Publish(ClockAt(At(detail::kLateEventWait + (3 * detail::kRateSlice))));
  EXPECT_TRUE(first->rates_known);
  EXPECT_TRUE(first->traffic->rates_known);
  EXPECT_EQ(first->traffic->RateOf({.pid = kClientPid, .create_time = kClock.system_time}),
            kSlicesASecond * kChunk);
  EXPECT_EQ(first->traffic->RateOf(
                {.pid = kClientPid, .create_time = ClockAt(At(kHalfSecond)).system_time}),
            0U)
      << "a PID used again since";
  EXPECT_EQ(RateOf(*first->traffic, kClientPid), kSlicesASecond * kChunk)
      << "from the session's start on";
  // Its slice has closed: the event counts in the totals alone.
  counters.Add(ClientTcp(payloads::kTcpSend4, kChunk, false), At(2 * detail::kRateSlice));
  const auto late =
      counters.Publish(ClockAt(At(detail::kLateEventWait + (4 * detail::kRateSlice))));
  EXPECT_EQ(late->traffic->by_pid.at(kClientPid).bytes_sent, 3 * kChunk);
  EXPECT_EQ(RateOf(*late->traffic, kClientPid), 0U);
}

TEST(NetworkCountersTest, PastTheKeyLimitTheLeastRecentKeysGo) {
  constexpr std::size_t kExtra = 10;
  NetworkCounters counters(kClock);
  etw::NetworkEvent event;
  event.protocol = etw::NetworkProtocol::kUdp;
  event.size = 1;
  for (std::size_t i = 0; i < detail::kMaxCounterKeys + kExtra; ++i) {
    event.pid = static_cast<std::uint32_t>(i);
    counters.Add(event, kStart);
  }
  const auto table = counters.Publish(ClockAt(kStart));
  EXPECT_EQ(table->counts.size(), detail::kMaxCounterKeys);
  EXPECT_FALSE(table->Find(UdpRow({.ipv6 = false, .port = 0, .pid = 0})).has_value());
  EXPECT_FALSE(table->Find(UdpRow({.ipv6 = false, .port = 0, .pid = kExtra - 1})).has_value());
  EXPECT_TRUE(table->Find(UdpRow({.ipv6 = false, .port = 0, .pid = kExtra})).has_value());
  EXPECT_EQ(table->traffic->by_pid.size(), detail::kMaxCounterKeys) << "the PIDs likewise";
  EXPECT_FALSE(RateOf(*table->traffic, kExtra - 1).has_value());
  EXPECT_TRUE(RateOf(*table->traffic, kExtra).has_value());
}

// Each PID sums its TCP connections, which count under PID 0 by key, and its UDP sockets, both
// families.
TEST(NetworkCountersTest, EachPidSumsItsTcpAndUdpTrafficWithRates) {
  NetworkCounters counters(kClock);
  counters.Add(ClientTcp(payloads::kTcpSend4, kChunk, false), kStart);
  counters.Add(ClientTcp(payloads::kTcpSend6, kChunk, false), kStart);
  counters.Add(ClientTcp(payloads::kTcpReceive4, 2 * kChunk, false), kStart);
  counters.Add(ClientTcp(payloads::kTcpReceive6, 0, false), kStart);
  counters.Add(Decoded(payloads::kUdpSend6, {.pid = kClientPid,
                                             .size = kChunk,
                                             .daddr = Remote(true),
                                             .saddr = Remote(true),
                                             .dport = kServerPort,
                                             .sport = kClientPort}),
               kStart);
  counters.Add(Decoded(payloads::kUdpReceive6, {.pid = kServerPid,
                                                .size = kChunk,
                                                .daddr = Remote(true),
                                                .saddr = Remote(true),
                                                .dport = kServerPort,
                                                .sport = kClientPort}),
               kStart);
  const auto first = counters.Publish(ClockAt(At(detail::kLateEventWait + kHalfSecond)));
  const snapshot::ProcessTraffic& traffic = *first->traffic;
  EXPECT_EQ(traffic.by_pid.size(), 2U) << "no PID 0";
  EXPECT_EQ(traffic.published, ClockAt(At(detail::kLateEventWait + kHalfSecond)).system_time);
  const snapshot::TrafficCounts client = traffic.by_pid.at(kClientPid);
  EXPECT_EQ(client.bytes_sent, 3 * kChunk);
  EXPECT_EQ(client.bytes_received, 2 * kChunk);
  EXPECT_EQ(client.send_rate, 6 * kChunk);
  EXPECT_EQ(client.receive_rate, 4 * kChunk);
  EXPECT_EQ(RateOf(traffic, kClientPid), 10 * kChunk);
  EXPECT_EQ(traffic.by_pid.at(kServerPid).bytes_received, kChunk);
  counters.Add(ClientTcp(payloads::kTcpSend4, kChunk, false), At(kHalfSecond));
  const auto second = counters.Publish(ClockAt(At(detail::kLateEventWait + (3 * kHalfSecond))));
  EXPECT_EQ(second->traffic->by_pid.at(kClientPid).send_rate, kChunk) << "the last interval";
  EXPECT_EQ(RateOf(*second->traffic, kServerPid), 0U) << "counted, no traffic since";
  EXPECT_FALSE(RateOf(*second->traffic, kServerPid + 1).has_value());
  EXPECT_EQ(first->traffic->by_pid.at(kClientPid).bytes_sent, 3 * kChunk) << "immutable";
}

// Loopback traffic counts by key and not in its process's traffic: 127.0.0.0/8, ::1 and
// IPv4-mapped 127.0.0.0/8. Another host's counts, IPv4 and IPv6.
TEST(NetworkCountersTest, LoopbackCountsByKeyButNotInItsProcess) {
  constexpr std::size_t kMarker = 10;
  constexpr std::array<std::uint8_t, etw::kNetworkAddressBytes> kTop{kLoopbackNet, 255, 255, 254};
  constexpr std::array<std::uint8_t, etw::kNetworkAddressBytes> kPrivate{10, 0, 0, 1};
  std::array<std::uint8_t, etw::kNetworkAddressBytes> mapped{};
  mapped.at(kMarker) = kMappedMarker;
  mapped.at(kMarker + 1) = kMappedMarker;
  mapped.at(kMarker + 2) = kLoopbackNet;
  mapped.back() = 1;
  const auto tcp = [](std::uint16_t id, std::uint32_t pid,
                      const std::array<std::uint8_t, etw::kNetworkAddressBytes>& remote) {
    return Decoded(id, {.pid = pid,
                        .size = kChunk,
                        .daddr = remote,
                        .saddr = remote,
                        .dport = kServerPort,
                        .sport = kClientPort});
  };
  NetworkCounters counters(kClock);
  for (const etw::NetworkEvent& event : {tcp(payloads::kTcpSend4, kClientPid, Loopback(false)),
                                         tcp(payloads::kTcpSend4, kClientPid, kTop),
                                         tcp(payloads::kTcpSend6, kClientPid, Loopback(true)),
                                         tcp(payloads::kTcpSend6, kClientPid, mapped)}) {
    EXPECT_FALSE(detail::CountsAsProcessTraffic(event));
    counters.Add(event, kStart);
  }
  for (const etw::NetworkEvent& event : {tcp(payloads::kTcpSend4, kServerPid, kPrivate),
                                         tcp(payloads::kTcpSend6, kServerPid, Remote(true))}) {
    EXPECT_TRUE(detail::CountsAsProcessTraffic(event));
    counters.Add(event, kStart);
  }
  const auto table = counters.Publish(ClockAt(kStart));
  EXPECT_FALSE(RateOf(*table->traffic, kClientPid).has_value()) << "loopback only";
  EXPECT_EQ(table->traffic->by_pid.at(kServerPid).bytes_sent, 2 * kChunk);
  // 127.0.0.1 and the IPv4-mapped event share a key; 127.255.255.254, ::1 and the two hosts have
  // one each.
  EXPECT_EQ(
      CountsOf(*table, TcpRow(false, snapshot::TcpState::kEstablished, kClientPid)).bytes_sent,
      2 * kChunk);
  EXPECT_EQ(table->counts.size(), 5U);
}

}  // namespace
}  // namespace qi::services
