// KernelNetworkDecoder over built payloads: each of the eight data events with the manifest's
// layout, the process's own end read from saddr for TCP and a UDP send and from daddr for a UDP
// receive, a layout or payload that disagrees with the fixed offsets, other events, and one
// schema lookup per event key.

#include "qi/etw/kernel_network.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "kernel_network_payloads.h"
#include "qi/common/expected.h"
#include "qi/etw/schema_cache.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

using test_payloads::Field;
using test_payloads::IsIpv6;
using test_payloads::kPointerBytes;
using test_payloads::kTcpReceive4;
using test_payloads::kTcpReceive6;
using test_payloads::kTcpSend4;
using test_payloads::kTcpSend6;
using test_payloads::kUdpReceive4;
using test_payloads::kUdpReceive6;
using test_payloads::kUdpSend4;
using test_payloads::kUdpSend6;
using test_payloads::ManifestLayout;
using test_payloads::Payload;
using test_payloads::WireFields;

constexpr std::uint32_t kPid = 4242;
constexpr std::uint32_t kSize = 1460;
constexpr std::uint16_t kSourcePort = 50000;
constexpr std::uint16_t kDestinationPort = 443;
constexpr std::uint32_t kErrorInvalidData = 13;
constexpr std::uint8_t kSource = 10;                           // 192.0.2.10 or 2001:db8::10.
constexpr std::uint8_t kDestination = 20;                      // 192.0.2.20 or 2001:db8::20.
constexpr std::array<std::uint8_t, 4> kTestNet{192, 0, 2, 0};  // TEST-NET-1.
constexpr std::array<std::uint8_t, 4> kDocumentation{0x20, 0x01, 0x0D, 0xB8};  // 2001:db8::/32.
constexpr std::size_t kShortPayload = 10;

[[nodiscard]] std::array<std::uint8_t, kNetworkAddressBytes> Address(bool ipv6, std::uint8_t host) {
  std::array<std::uint8_t, kNetworkAddressBytes> address{};
  std::ranges::copy(ipv6 ? kDocumentation : kTestNet, address.begin());
  if (ipv6) {
    address.back() = host;
  } else {
    address.at(kTestNet.size() - 1) = host;
  }
  return address;
}

[[nodiscard]] WireFields Wire(std::uint16_t id) {
  return {.pid = kPid,
          .size = kSize,
          .daddr = Address(IsIpv6(id), kDestination),
          .saddr = Address(IsIpv6(id), kSource),
          .dport = kDestinationPort,
          .sport = kSourcePort};
}

[[nodiscard]] Result<std::optional<NetworkEvent>> DecodeBuilt(std::uint16_t id) {
  const std::vector<std::byte> payload = Payload(id, Wire(id));
  return KernelNetworkDecoder::Decode(id, ManifestLayout(id), payload, kPointerBytes);
}

TEST(KernelNetworkTest, EachDataEventDecodesWithItsOwnEndAsLocal) {
  struct Case {
    std::uint16_t id;
    NetworkProtocol protocol;
    NetworkDirection direction;
    bool own_end_is_source;
  };
  constexpr std::array<Case, 8> kCases{{
      {.id = kTcpSend4,
       .protocol = NetworkProtocol::kTcp,
       .direction = NetworkDirection::kSend,
       .own_end_is_source = true},
      {.id = kTcpReceive4,
       .protocol = NetworkProtocol::kTcp,
       .direction = NetworkDirection::kReceive,
       .own_end_is_source = true},
      {.id = kTcpSend6,
       .protocol = NetworkProtocol::kTcp,
       .direction = NetworkDirection::kSend,
       .own_end_is_source = true},
      {.id = kTcpReceive6,
       .protocol = NetworkProtocol::kTcp,
       .direction = NetworkDirection::kReceive,
       .own_end_is_source = true},
      {.id = kUdpSend4,
       .protocol = NetworkProtocol::kUdp,
       .direction = NetworkDirection::kSend,
       .own_end_is_source = true},
      {.id = kUdpReceive4,
       .protocol = NetworkProtocol::kUdp,
       .direction = NetworkDirection::kReceive,
       .own_end_is_source = false},
      {.id = kUdpSend6,
       .protocol = NetworkProtocol::kUdp,
       .direction = NetworkDirection::kSend,
       .own_end_is_source = true},
      {.id = kUdpReceive6,
       .protocol = NetworkProtocol::kUdp,
       .direction = NetworkDirection::kReceive,
       .own_end_is_source = false},
  }};
  for (const Case& test : kCases) {
    const Result<std::optional<NetworkEvent>> decoded = DecodeBuilt(test.id);
    ASSERT_TRUE(decoded.has_value()) << test.id << ": " << decoded.error().ToString();
    ASSERT_TRUE(decoded->has_value()) << test.id;
    const NetworkEvent& event = **decoded;
    const bool ipv6 = IsIpv6(test.id);
    EXPECT_EQ(event.protocol, test.protocol) << test.id;
    EXPECT_EQ(event.direction, test.direction) << test.id;
    EXPECT_EQ(event.ipv6, ipv6) << test.id;
    EXPECT_EQ(event.pid, kPid) << test.id;
    EXPECT_EQ(event.size, kSize) << test.id;
    const std::uint8_t local = test.own_end_is_source ? kSource : kDestination;
    const std::uint8_t remote = test.own_end_is_source ? kDestination : kSource;
    EXPECT_EQ(event.local_address, Address(ipv6, local)) << test.id;
    EXPECT_EQ(event.remote_address, Address(ipv6, remote)) << test.id;
    EXPECT_EQ(event.local_port, test.own_end_is_source ? kSourcePort : kDestinationPort) << test.id;
    EXPECT_EQ(event.remote_port, test.own_end_is_source ? kDestinationPort : kSourcePort)
        << test.id;
  }
}

TEST(KernelNetworkTest, ALayoutThatMovesAFixedFieldIsAnError) {
  native::EtwLayout narrow = ManifestLayout(kTcpSend4);
  narrow.fields.at(2).in_type = native::etw_in_type::kUInt16;  // daddr 2 bytes: saddr moves.
  native::EtwLayout extra = ManifestLayout(kTcpSend4);
  extra.fields.insert(extra.fields.begin(), Field(L"flags", native::etw_in_type::kUInt32));
  const std::vector<std::byte> payload = Payload(kTcpSend4, Wire(kTcpSend4));
  for (const native::EtwLayout& layout : {narrow, extra}) {
    const Result<std::optional<NetworkEvent>> decoded =
        KernelNetworkDecoder::Decode(kTcpSend4, layout, payload, kPointerBytes);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code(), kErrorInvalidData);
  }
}

TEST(KernelNetworkTest, AnIpv4LayoutOnAnIpv6EventIsAnError) {
  const std::vector<std::byte> payload = Payload(kTcpSend6, Wire(kTcpSend6));
  const Result<std::optional<NetworkEvent>> decoded =
      KernelNetworkDecoder::Decode(kTcpSend6, ManifestLayout(kTcpSend4), payload, kPointerBytes);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code(), kErrorInvalidData);
}

TEST(KernelNetworkTest, APayloadShorterThanTheFixedFieldsIsAnError) {
  std::vector<std::byte> payload = Payload(kUdpSend4, Wire(kUdpSend4));
  payload.resize(kShortPayload);
  const Result<std::optional<NetworkEvent>> decoded =
      KernelNetworkDecoder::Decode(kUdpSend4, ManifestLayout(kUdpSend4), payload, kPointerBytes);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code(), kErrorInvalidData);
}

TEST(KernelNetworkTest, OtherEventsAndProvidersDecodeToNothing) {
  constexpr std::uint16_t kCopy = 18;  // Protocol copied data on behalf of user.
  const std::vector<std::byte> payload = Payload(kTcpSend4, Wire(kTcpSend4));
  const Result<std::optional<NetworkEvent>> copy =
      KernelNetworkDecoder::Decode(kCopy, ManifestLayout(kTcpSend4), payload, kPointerBytes);
  ASSERT_TRUE(copy.has_value());
  EXPECT_FALSE(copy->has_value());

  int lookups = 0;
  SchemaCache schemas([&lookups](const native::EtwEvent& event) {
    ++lookups;
    return Result<native::EtwLayout>(ManifestLayout(event.id));
  });
  KernelNetworkDecoder decoder(schemas);
  native::EtwEvent other;
  other.id = kTcpSend4;
  other.payload = payload;
  const Result<std::optional<NetworkEvent>> decoded = decoder.Decode(other);
  ASSERT_TRUE(decoded.has_value());
  EXPECT_FALSE(decoded->has_value());
  EXPECT_EQ(lookups, 0);
}

TEST(KernelNetworkTest, EachEventKeyIsLookedUpOnce) {
  int lookups = 0;
  SchemaCache schemas([&lookups](const native::EtwEvent& event) {
    ++lookups;
    return Result<native::EtwLayout>(ManifestLayout(event.id));
  });
  KernelNetworkDecoder decoder(schemas);
  const std::vector<std::byte> send = Payload(kTcpSend4, Wire(kTcpSend4));
  const std::vector<std::byte> receive = Payload(kTcpReceive4, Wire(kTcpReceive4));
  native::EtwEvent event;
  event.provider = kKernelNetworkProvider;
  for (int i = 0; i < 3; ++i) {
    event.id = kTcpSend4;
    event.payload = send;
    ASSERT_TRUE(decoder.Decode(event).has_value());
    event.id = kTcpReceive4;
    event.payload = receive;
    ASSERT_TRUE(decoder.Decode(event).has_value());
  }
  EXPECT_EQ(lookups, 2);
}

}  // namespace
}  // namespace qi::etw
