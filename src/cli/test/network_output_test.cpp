// qi network's rows as text and CSV: the remote name beside its address, port names, numeric with
// -n, the local address as numbers, a UDP row's remote end, an escaped field, the creation time,
// and the failure lines. The address, endpoint and process text are services'
// (network_text_test.cpp).

#include "qi/cli/network_output.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

#include "network_texts.h"
#include "qi/common/error.h"
#include "qi/enrich/address_name.h"
#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshot.h"

namespace qi::cli {
namespace {

using snapshot::EndpointRow;
using snapshot::IpAddress;
using snapshot::Protocol;
using snapshot::TcpState;

constexpr std::uint32_t kMockPid = 7710;
constexpr std::uint16_t kLocalPort = 50312;
constexpr std::uint16_t kHttps = 443;
constexpr std::uint16_t kEpmap = 135;
constexpr std::uint32_t kErrorAccessDenied = 5;
// 2026-12-18T10:20:30Z in FILETIME units.
constexpr std::uint64_t kCreated = 134420628300000000;

[[nodiscard]] constexpr IpAddress V4(const std::array<std::uint8_t, 4>& bytes) {
  IpAddress address;
  std::ranges::copy(bytes, address.bytes.begin());
  return address;
}

constexpr IpAddress kLocal = V4({192, 0, 2, 10});
constexpr IpAddress kRemote = V4({198, 51, 100, 7});

[[nodiscard]] IpAddress Loopback6() {
  IpAddress address;
  address.ipv6 = true;
  address.bytes.back() = 1;
  return address;
}

[[nodiscard]] EndpointRow Connection() {
  EndpointRow row;
  row.protocol = Protocol::kTcp;
  row.local_address = kLocal;
  row.local_port = kLocalPort;
  row.remote_address = kRemote;
  row.remote_port = kHttps;
  row.state = TcpState::kEstablished;
  row.pid = kMockPid;
  row.created = kCreated;
  row.process_name = L"mockapp.exe";
  return row;
}

// kLocal has a name too: a row's local address prints as numbers all the same.
[[nodiscard]] services::AddressNameMap Names() {
  return {{kRemote, {.outcome = enrich::NameOutcome::kNamed, .name = L"mock.test"}},
          {kLocal, {.outcome = enrich::NameOutcome::kNamed, .name = L"local.test"}}};
}

[[nodiscard]] snapshot::PortNames Ports() {
  return {{.protocol = Protocol::kTcp, .port = kEpmap, .name = L"epmap"},
          {.protocol = Protocol::kTcp, .port = kHttps, .name = L"https"}};
}

TEST(NetworkOutputTest, ATextRowHasNamesByDefaultAndNumbersWithN) {
  const NetworkTexts texts = test::MockNetworkTexts();
  const services::AddressNameMap names = Names();
  const snapshot::PortNames ports = Ports();
  const NetworkNaming named{.names = &names, .ports = &ports, .numeric = false};
  EXPECT_EQ(FormatNetworkRow(Connection(), named, texts),
            L"mockapp.exe              pid: 7710   TCP   192.0.2.10:50312               "
            L"198.51.100.7:https (mock.test) ESTABLISHED  ");
  const NetworkNaming numeric{.names = &names, .ports = &ports, .numeric = true};
  EXPECT_EQ(FormatNetworkRow(Connection(), numeric, texts),
            L"mockapp.exe              pid: 7710   TCP   192.0.2.10:50312               "
            L"198.51.100.7:443               ESTABLISHED  ");
}

TEST(NetworkOutputTest, AUdpRowHasNoRemoteEnd) {
  const NetworkTexts texts = test::MockNetworkTexts();
  EndpointRow row;
  row.protocol = Protocol::kUdp;
  row.local_address = Loopback6();
  row.local_port = kLocalPort;
  row.pid = kMockPid;
  row.process_name = L"mockapp.exe";
  row.service = L"MockService";
  const NetworkNaming naming{.names = nullptr, .ports = nullptr, .numeric = false};
  EXPECT_EQ(FormatNetworkRow(row, naming, texts),
            L"mockapp.exe              pid: 7710   UDP6  [::1]:50312                    *:*"
            L"                                         MockService");
  EXPECT_EQ(NetworkCsvRow(row, naming, texts), L"mockapp.exe,7710,UDP6,::1,50312,,,,MockService,,");
}

TEST(NetworkOutputTest, ACsvRowHasSeparatePortsAndTheCreationTime) {
  const NetworkTexts texts = test::MockNetworkTexts();
  const services::AddressNameMap names = Names();
  const snapshot::PortNames ports = Ports();
  const NetworkNaming named{.names = &names, .ports = &ports, .numeric = false};
  EXPECT_EQ(NetworkCsvRow(Connection(), named, texts),
            L"mockapp.exe,7710,TCP,192.0.2.10,50312,198.51.100.7,443,ESTABLISHED,,"
            L"2026-12-18T10:20:30Z,mock.test");
  const NetworkNaming numeric{.names = &names, .ports = &ports, .numeric = true};
  EndpointRow row = Connection();
  row.process_name = L"=mock,app.exe";
  EXPECT_EQ(NetworkCsvRow(row, numeric, texts),
            L"\"'=mock,app.exe\",7710,TCP,192.0.2.10,50312,198.51.100.7,443,ESTABLISHED,,"
            L"2026-12-18T10:20:30Z,");
}

TEST(NetworkOutputTest, FailureLines) {
  const NetworkTexts texts = test::MockNetworkTexts();
  EXPECT_EQ(NetworkFailure(L"mock", texts), L"qi: endpoint list failed: mock");
  EXPECT_EQ(NetworkTableFailure({.family = snapshot::EndpointFamily::kTcp6,
                                 .error = Error::Win32(kErrorAccessDenied, L"mock table")},
                                texts),
            L"qi: TCP6 endpoints could not be read: mock table: Win32 error 5 (0x00000005)");
}

}  // namespace
}  // namespace qi::cli
