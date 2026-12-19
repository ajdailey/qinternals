// The endpoint table decoders over built replies: each family's row, no rows, a short reply, a row
// count past the reply and bytes past the last row.

#include "endpoint_decoders.h"

#include <gtest/gtest.h>
#include <winsock2.h>
#include <ws2tcpip.h>
// iphlpapi.h needs winsock2.h first.
#include <iphlpapi.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

#include "qi/native/endpoints.h"

namespace qi::native::detail {
namespace {

constexpr std::uint32_t kErrorInvalidData = 13;
constexpr std::array kFamilies{EndpointFamily::kTcp4, EndpointFamily::kTcp6, EndpointFamily::kUdp4,
                               EndpointFamily::kUdp6};
constexpr std::array<std::uint8_t, 4> kLocal4{127, 0, 0, 1};
constexpr std::array<std::uint8_t, 4> kRemote4{192, 0, 2, 1};  // TEST-NET-1.
constexpr std::array<std::uint8_t, kIpAddressBytes> kLocal6{0, 0, 0, 0, 0, 0, 0, 0,
                                                            0, 0, 0, 0, 0, 0, 0, 1};
constexpr std::array<std::uint8_t, kIpAddressBytes> kRemote6{0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0,
                                                             0,    0,    0,    0,    0, 0, 0, 2};
constexpr std::uint16_t kHttp = 80;
constexpr std::uint16_t kHttps = 443;
constexpr std::uint16_t kEphemeral = 50000;
constexpr unsigned kByteBits = 8;
constexpr DWORD kLowByte = 0xFF;
constexpr DWORD kMockPid = 4242;
constexpr DWORD kMockScope = 7;
constexpr std::uint64_t kMockStamp = 0x01DB0000'12345678;
constexpr std::uint64_t kMockOwnerWord = 0xABCD;
constexpr std::size_t kTrailingBytes = 7;

// A row's port field: network order in the low 16 bits.
[[nodiscard]] constexpr DWORD PortField(std::uint16_t port) {
  return ((port & kLowByte) << kByteBits) | (DWORD{port} >> kByteBits);
}

// The bytes of a reply after its header.
struct Room {
  std::size_t rows = 0;
  std::size_t extra = 0;  // Bytes after the rows.
};

// A reply with `count` in its header, then `room`.
[[nodiscard]] std::vector<std::byte> Reply(EndpointFamily family, DWORD count, const Room& room) {
  std::vector<std::byte> bytes(EndpointTableHeader(family) + (room.rows * EndpointRowSize(family)) +
                               room.extra);
  std::memcpy(bytes.data(), &count, sizeof(count));
  return bytes;
}

// A reply holding `row` alone.
template <typename Row>
[[nodiscard]] std::vector<std::byte> ReplyOf(EndpointFamily family, const Row& row) {
  std::vector<std::byte> bytes = Reply(family, 1, {.rows = 1});
  std::memcpy(std::span(bytes).subspan(EndpointTableHeader(family)).data(), &row, sizeof(row));
  return bytes;
}

template <typename Row>
void SetStampAndOwner(Row& row) {
  row.dwOwningPid = kMockPid;
  std::memcpy(&row.liCreateTimestamp, &kMockStamp, sizeof(kMockStamp));
  row.OwningModuleInfo[0] = kMockOwnerWord;
}

[[nodiscard]] std::array<std::uint8_t, kIpAddressBytes> Padded(
    const std::array<std::uint8_t, 4>& v4) {
  std::array<std::uint8_t, kIpAddressBytes> bytes{};
  std::memcpy(bytes.data(), v4.data(), v4.size());
  return bytes;
}

TEST(EndpointDecodersTest, EachFamilyDecodesNoRows) {
  for (const EndpointFamily family : kFamilies) {
    const auto rows = DecodeEndpointTable(family, Reply(family, 0, {}));
    ASSERT_TRUE(rows) << rows.error().ToString();
    EXPECT_TRUE(rows->empty());
  }
}

TEST(EndpointDecodersTest, AReplyShorterThanItsHeaderIsRefused) {
  for (const EndpointFamily family : kFamilies) {
    std::vector<std::byte> bytes = Reply(family, 0, {});
    bytes.pop_back();
    const auto rows = DecodeEndpointTable(family, bytes);
    ASSERT_FALSE(rows);
    EXPECT_EQ(rows.error().code(), kErrorInvalidData);
    EXPECT_FALSE(DecodeEndpointTable(family, {}));
  }
}

TEST(EndpointDecodersTest, ARowCountPastTheReplyIsRefused) {
  for (const EndpointFamily family : kFamilies) {
    const auto rows = DecodeEndpointTable(
        family, Reply(family, 2, {.rows = 1, .extra = EndpointRowSize(family) - 1}));
    ASSERT_FALSE(rows);
    EXPECT_EQ(rows.error().code(), kErrorInvalidData);
    EXPECT_FALSE(
        DecodeEndpointTable(family, Reply(family, std::numeric_limits<DWORD>::max(), {.rows = 1})));
  }
}

TEST(EndpointDecodersTest, BytesPastTheLastRowAreIgnored) {
  for (const EndpointFamily family : kFamilies) {
    const auto rows =
        DecodeEndpointTable(family, Reply(family, 1, {.rows = 2, .extra = kTrailingBytes}));
    ASSERT_TRUE(rows) << rows.error().ToString();
    EXPECT_EQ(rows->size(), 1U);
  }
}

TEST(EndpointDecodersTest, ATcp4RowDecodes) {
  MIB_TCPROW_OWNER_MODULE row{};
  row.dwState = MIB_TCP_STATE_ESTAB;
  std::memcpy(&row.dwLocalAddr, kLocal4.data(), kLocal4.size());
  row.dwLocalPort = PortField(kEphemeral);
  std::memcpy(&row.dwRemoteAddr, kRemote4.data(), kRemote4.size());
  row.dwRemotePort = PortField(kHttps);
  SetStampAndOwner(row);
  const auto rows = DecodeEndpointTable(EndpointFamily::kTcp4, ReplyOf(EndpointFamily::kTcp4, row));
  ASSERT_TRUE(rows) << rows.error().ToString();
  ASSERT_EQ(rows->size(), 1U);
  const EndpointEntry& entry = rows->front();
  EXPECT_EQ(entry.family, EndpointFamily::kTcp4);
  EXPECT_EQ(
      entry.local,
      (IpEndpoint{.ipv6 = false, .address = Padded(kLocal4), .scope_id = 0, .port = kEphemeral}));
  EXPECT_EQ(
      entry.remote,
      (IpEndpoint{.ipv6 = false, .address = Padded(kRemote4), .scope_id = 0, .port = kHttps}));
  EXPECT_EQ(entry.state, static_cast<std::uint32_t>(MIB_TCP_STATE_ESTAB));
  EXPECT_EQ(entry.pid, kMockPid);
  EXPECT_EQ(entry.create_time, kMockStamp);
  EXPECT_EQ(entry.owner_info.front(), kMockOwnerWord);
}

TEST(EndpointDecodersTest, ATcp6RowDecodes) {
  MIB_TCP6ROW_OWNER_MODULE row{};
  std::memcpy(&row.ucLocalAddr, kLocal6.data(), kLocal6.size());
  row.dwLocalScopeId = kMockScope;
  row.dwLocalPort = PortField(kHttp);
  std::memcpy(&row.ucRemoteAddr, kRemote6.data(), kRemote6.size());
  row.dwRemotePort = PortField(kHttps);
  row.dwState = MIB_TCP_STATE_LISTEN;
  SetStampAndOwner(row);
  const auto rows = DecodeEndpointTable(EndpointFamily::kTcp6, ReplyOf(EndpointFamily::kTcp6, row));
  ASSERT_TRUE(rows) << rows.error().ToString();
  ASSERT_EQ(rows->size(), 1U);
  const EndpointEntry& entry = rows->front();
  EXPECT_EQ(entry.local,
            (IpEndpoint{.ipv6 = true, .address = kLocal6, .scope_id = kMockScope, .port = kHttp}));
  EXPECT_EQ(entry.remote,
            (IpEndpoint{.ipv6 = true, .address = kRemote6, .scope_id = 0, .port = kHttps}));
  EXPECT_EQ(entry.state, static_cast<std::uint32_t>(MIB_TCP_STATE_LISTEN));
  EXPECT_EQ(entry.pid, kMockPid);
  EXPECT_EQ(entry.create_time, kMockStamp);
  EXPECT_EQ(entry.owner_info.front(), kMockOwnerWord);
}

TEST(EndpointDecodersTest, UdpRowsDecodeWithNoRemoteAndNoState) {
  MIB_UDPROW_OWNER_MODULE v4{};
  std::memcpy(&v4.dwLocalAddr, kLocal4.data(), kLocal4.size());
  v4.dwLocalPort = PortField(kHttp);
  SetStampAndOwner(v4);
  const auto rows4 = DecodeEndpointTable(EndpointFamily::kUdp4, ReplyOf(EndpointFamily::kUdp4, v4));
  ASSERT_TRUE(rows4) << rows4.error().ToString();
  ASSERT_EQ(rows4->size(), 1U);
  EXPECT_EQ(rows4->front().local.port, kHttp);
  EXPECT_EQ(rows4->front().local.address, Padded(kLocal4));
  EXPECT_EQ(rows4->front().remote, IpEndpoint{});
  EXPECT_EQ(rows4->front().state, 0U);
  EXPECT_EQ(rows4->front().pid, kMockPid);

  MIB_UDP6ROW_OWNER_MODULE v6{};
  std::memcpy(&v6.ucLocalAddr, kLocal6.data(), kLocal6.size());
  v6.dwLocalScopeId = kMockScope;
  v6.dwLocalPort = PortField(kHttps);
  SetStampAndOwner(v6);
  const auto rows6 = DecodeEndpointTable(EndpointFamily::kUdp6, ReplyOf(EndpointFamily::kUdp6, v6));
  ASSERT_TRUE(rows6) << rows6.error().ToString();
  ASSERT_EQ(rows6->size(), 1U);
  EXPECT_EQ(rows6->front().local,
            (IpEndpoint{.ipv6 = true, .address = kLocal6, .scope_id = kMockScope, .port = kHttps}));
  EXPECT_TRUE(rows6->front().remote.ipv6);
  EXPECT_EQ(rows6->front().create_time, kMockStamp);
}

}  // namespace
}  // namespace qi::native::detail
