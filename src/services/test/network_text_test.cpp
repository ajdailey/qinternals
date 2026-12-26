// The endpoint text qi network and the Network tab share: an address with its name and port name,
// numbers with numeric, IPv6 addresses in brackets, the process column's words, the creation time,
// and what each counter status shows in a row's counter cells.

#include "qi/services/network_text.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

#include "qi/enrich/address_name.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_service.h"
#include "qi/services/time_text.h"
#include "qi/snapshot/endpoint_snapshot.h"

namespace qi::services {
namespace {

using snapshot::EndpointRow;
using snapshot::IpAddress;
using snapshot::Protocol;
using snapshot::TcpState;

constexpr std::uint16_t kEpmap = 135;
constexpr std::uint16_t kHttps = 443;
constexpr std::uint16_t kLocalPort = 50312;
constexpr std::uint32_t kMockPid = 7710;
// 2026-12-18T10:20:30Z in FILETIME units.
constexpr std::uint64_t kCreated = 134420628300000000;

[[nodiscard]] constexpr IpAddress V4(const std::array<std::uint8_t, 4>& bytes) {
  IpAddress address;
  std::ranges::copy(bytes, address.bytes.begin());
  return address;
}

constexpr IpAddress kRemote = V4({198, 51, 100, 7});

[[nodiscard]] IpAddress Loopback6() {
  IpAddress address;
  address.ipv6 = true;
  address.bytes.back() = 1;
  return address;
}

// 2001:db8::7, of the documentation prefix.
[[nodiscard]] IpAddress Remote6() {
  constexpr std::array<std::uint8_t, 4> kDocumentation{0x20, 0x01, 0x0D, 0xB8};
  constexpr std::uint8_t kHost = 7;
  IpAddress address;
  address.ipv6 = true;
  std::ranges::copy(kDocumentation, address.bytes.begin());
  address.bytes.back() = kHost;
  return address;
}

[[nodiscard]] NetworkProcessWords Words() {
  return {.no_process = L"(no process)", .exited = L"(exited)"};
}

TEST(NetworkTextTest, TheAddressAlwaysShowsWithItsNameBesideItUnlessNumeric) {
  const AddressNameMap names{
      {kRemote, {.outcome = enrich::NameOutcome::kNamed, .name = L"mock.test"}},
      {Remote6(), {.outcome = enrich::NameOutcome::kNamed, .name = L"six.test"}}};
  const snapshot::PortNames ports{{.protocol = Protocol::kTcp, .port = kEpmap, .name = L"epmap"},
                                  {.protocol = Protocol::kTcp, .port = kHttps, .name = L"https"}};
  const NetworkNaming named{.names = &names, .ports = &ports, .numeric = false};
  EXPECT_EQ(NetworkEndpointText(kRemote, kHttps, Protocol::kTcp, named),
            L"198.51.100.7:https (mock.test)");
  EXPECT_EQ(NetworkEndpointText(kRemote, kHttps, Protocol::kUdp, named),
            L"198.51.100.7:443 (mock.test)");
  EXPECT_EQ(NetworkEndpointText(Loopback6(), kEpmap, Protocol::kTcp, named), L"[::1]:epmap");
  EXPECT_EQ(NetworkEndpointText(Loopback6(), kLocalPort, Protocol::kUdp, named), L"[::1]:50312");
  EXPECT_EQ(NetworkEndpointText(Remote6(), kHttps, Protocol::kTcp, named),
            L"[2001:db8::7]:https (six.test)");
  EXPECT_EQ(NetworkNameText(kRemote, named), L"mock.test");
  EXPECT_EQ(NetworkNameText(Loopback6(), named), L"");
  const NetworkNaming numeric{.names = &names, .ports = &ports, .numeric = true};
  EXPECT_EQ(NetworkEndpointText(kRemote, kHttps, Protocol::kTcp, numeric), L"198.51.100.7:443");
  EXPECT_EQ(NetworkNameText(kRemote, numeric), L"");
  // The local end: its address without a name, its port named.
  EXPECT_EQ(NetworkEndpointText(kRemote, kHttps, Protocol::kTcp, LocalNaming(named)),
            L"198.51.100.7:https");
  // An abandoned lookup gives no name.
  const AddressNameMap abandoned{{kRemote, {.outcome = enrich::NameOutcome::kAbandoned}}};
  EXPECT_EQ(NetworkNameText(kRemote, {.names = &abandoned, .ports = nullptr, .numeric = false}),
            L"");
}

TEST(NetworkTextTest, TheProcessColumnNamesPidZeroAndAnExitedOwner) {
  EndpointRow row;
  row.pid = kMockPid;
  row.process_name = L"mockapp.exe";
  EXPECT_EQ(NetworkProcessText(row, Words()), L"mockapp.exe");
  row.owner_exited = true;
  row.process_name.clear();
  EXPECT_EQ(NetworkProcessText(row, Words()), L"(exited)");
  row.pid = 0;
  EXPECT_EQ(NetworkProcessText(row, Words()), L"(no process)");
}

TEST(NetworkTextTest, TheCreationTimeIsUtcAndEmptyWhenUnknown) {
  EXPECT_EQ(CreatedText(kCreated), L"2026-12-18T10:20:30Z");
  EXPECT_EQ(CreatedText(0), L"");
}

TEST(NetworkTextTest, TheLocalCreationTimeIsEmptyWhenUnknownOrBefore1970) {
  // 1969-12-31T23:59:59Z in FILETIME units.
  constexpr std::uint64_t kBeforeUnixEpoch = 116444735990000000;
  EXPECT_EQ(CreatedLocalText(kCreated), LocalTimeText(kCreated));
  EXPECT_EQ(CreatedLocalText(kBeforeUnixEpoch), L"");
  EXPECT_EQ(CreatedLocalText(0), L"");
}

TEST(NetworkTextTest, EachCounterStatusHasItsCellAndAListenerIsBlank) {
  EndpointRow connection;
  connection.state = TcpState::kEstablished;
  connection.pid = kMockPid;
  EXPECT_EQ(CounterCellOf(connection, CounterStatus::kOff), CounterCell::kBlank);
  EXPECT_EQ(CounterCellOf(connection, CounterStatus::kStarting), CounterCell::kBlank);
  EXPECT_EQ(CounterCellOf(connection, CounterStatus::kAdministrator), CounterCell::kAdministrator);
  EXPECT_EQ(CounterCellOf(connection, CounterStatus::kUnavailable), CounterCell::kUnavailable);
  EXPECT_EQ(CounterCellOf(connection, CounterStatus::kCounting), CounterCell::kCounts);
  EndpointRow listener = connection;
  listener.state = TcpState::kListen;
  for (const CounterStatus status :
       {CounterStatus::kAdministrator, CounterStatus::kUnavailable, CounterStatus::kCounting}) {
    EXPECT_EQ(CounterCellOf(listener, status), CounterCell::kBlank);
  }
  EndpointRow udp;
  udp.protocol = Protocol::kUdp;
  EXPECT_EQ(CounterCellOf(udp, CounterStatus::kCounting), CounterCell::kCounts);
}

// The Processes tab's Network column: every status, no row left out.
TEST(NetworkTextTest, AProcessCounterCellFollowsTheStatus) {
  EXPECT_EQ(CounterCellOf(CounterStatus::kOff), CounterCell::kBlank);
  EXPECT_EQ(CounterCellOf(CounterStatus::kStarting), CounterCell::kBlank);
  EXPECT_EQ(CounterCellOf(CounterStatus::kAdministrator), CounterCell::kAdministrator);
  EXPECT_EQ(CounterCellOf(CounterStatus::kUnavailable), CounterCell::kUnavailable);
  EXPECT_EQ(CounterCellOf(CounterStatus::kCounting), CounterCell::kCounts);
}

}  // namespace
}  // namespace qi::services
