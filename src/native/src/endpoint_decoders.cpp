#include "endpoint_decoders.h"

#include <winsock2.h>
#include <ws2tcpip.h>
// iphlpapi.h needs winsock2.h first.
#include <iphlpapi.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace qi::native::detail {
namespace {

constexpr std::uint32_t kErrorInvalidData = 13;  // ERROR_INVALID_DATA
constexpr unsigned kByteBits = 8;
constexpr std::uint32_t kPortMask = 0xFFFF;
constexpr std::uint32_t kLowByte = 0xFF;

static_assert(sizeof(MIB_TCP6ROW_OWNER_MODULE::ucLocalAddr) == kIpAddressBytes);
static_assert(sizeof(MIB_TCPROW_OWNER_MODULE::OwningModuleInfo) ==
              kOwnerInfoWords * sizeof(std::uint64_t));

// A T copied from `bytes` at `offset`, with no alignment needed; nullopt when it does not fit.
template <typename T>
  requires std::is_trivially_copyable_v<T>
[[nodiscard]] std::optional<T> ReadAt(std::span<const std::byte> bytes,
                                      std::size_t offset) noexcept {
  if (offset > bytes.size() || bytes.size() - offset < sizeof(T)) {
    return std::nullopt;
  }
  T value{};
  std::memcpy(&value, bytes.subspan(offset).data(), sizeof(T));
  return value;
}

// A port field: network order in the low 16 bits.
[[nodiscard]] std::uint16_t PortOf(DWORD field) noexcept {
  const std::uint32_t value = field & kPortMask;
  return static_cast<std::uint16_t>(((value & kLowByte) << kByteBits) | (value >> kByteBits));
}

// An IPv4 address field: network order in memory.
[[nodiscard]] IpEndpoint V4(DWORD address) noexcept {
  IpEndpoint endpoint;
  std::memcpy(endpoint.address.data(), &address, sizeof(address));
  return endpoint;
}

[[nodiscard]] IpEndpoint V6(std::span<const UCHAR> address) noexcept {
  IpEndpoint endpoint;
  endpoint.ipv6 = true;
  std::memcpy(endpoint.address.data(), address.data(),
              std::min(address.size(), endpoint.address.size()));
  return endpoint;
}

// liCreateTimestamp, read without the union's members.
[[nodiscard]] std::uint64_t StampOf(const LARGE_INTEGER& stamp) noexcept {
  std::uint64_t value = 0;
  std::memcpy(&value, &stamp, sizeof(value));
  return value;
}

template <typename Row>
void CopyOwnerInfo(const Row& row, EndpointEntry& entry) {
  std::ranges::copy(row.OwningModuleInfo, entry.owner_info.begin());
}

[[nodiscard]] EndpointEntry EntryOf(const MIB_TCPROW_OWNER_MODULE& row) {
  EndpointEntry entry;
  entry.family = EndpointFamily::kTcp4;
  entry.local = V4(row.dwLocalAddr);
  entry.local.port = PortOf(row.dwLocalPort);
  entry.remote = V4(row.dwRemoteAddr);
  entry.remote.port = PortOf(row.dwRemotePort);
  entry.state = row.dwState;
  entry.pid = row.dwOwningPid;
  entry.create_time = StampOf(row.liCreateTimestamp);
  CopyOwnerInfo(row, entry);
  return entry;
}

[[nodiscard]] EndpointEntry EntryOf(const MIB_TCP6ROW_OWNER_MODULE& row) {
  EndpointEntry entry;
  entry.family = EndpointFamily::kTcp6;
  entry.local = V6(row.ucLocalAddr);
  entry.local.scope_id = row.dwLocalScopeId;
  entry.local.port = PortOf(row.dwLocalPort);
  entry.remote = V6(row.ucRemoteAddr);
  entry.remote.scope_id = row.dwRemoteScopeId;
  entry.remote.port = PortOf(row.dwRemotePort);
  entry.state = row.dwState;
  entry.pid = row.dwOwningPid;
  entry.create_time = StampOf(row.liCreateTimestamp);
  CopyOwnerInfo(row, entry);
  return entry;
}

[[nodiscard]] EndpointEntry EntryOf(const MIB_UDPROW_OWNER_MODULE& row) {
  EndpointEntry entry;
  entry.family = EndpointFamily::kUdp4;
  entry.local = V4(row.dwLocalAddr);
  entry.local.port = PortOf(row.dwLocalPort);
  entry.pid = row.dwOwningPid;
  entry.create_time = StampOf(row.liCreateTimestamp);
  CopyOwnerInfo(row, entry);
  return entry;
}

[[nodiscard]] EndpointEntry EntryOf(const MIB_UDP6ROW_OWNER_MODULE& row) {
  EndpointEntry entry;
  entry.family = EndpointFamily::kUdp6;
  entry.local = V6(row.ucLocalAddr);
  entry.local.scope_id = row.dwLocalScopeId;
  entry.local.port = PortOf(row.dwLocalPort);
  entry.remote.ipv6 = true;
  entry.pid = row.dwOwningPid;
  entry.create_time = StampOf(row.liCreateTimestamp);
  CopyOwnerInfo(row, entry);
  return entry;
}

[[nodiscard]] Error Invalid(std::wstring operation) {
  return Error::Win32(kErrorInvalidData, std::move(operation));
}

template <typename Row>
[[nodiscard]] Result<std::vector<EndpointEntry>> DecodeRows(std::span<const std::byte> reply,
                                                            std::size_t header) {
  const std::optional<DWORD> count = ReadAt<DWORD>(reply, 0);
  if (!count || reply.size() < header) {
    return std::unexpected(
        Invalid(std::format(L"endpoint table: a reply of {} bytes has no header", reply.size())));
  }
  if (*count > (reply.size() - header) / sizeof(Row)) {
    return std::unexpected(Invalid(std::format(
        L"endpoint table: {} rows pass the end of a reply of {} bytes", *count, reply.size())));
  }
  std::vector<EndpointEntry> rows;
  rows.reserve(*count);
  for (std::size_t i = 0; i < *count; ++i) {
    const std::optional<Row> row = ReadAt<Row>(reply, header + (i * sizeof(Row)));
    if (!row) {
      return std::unexpected(Invalid(L"endpoint table: a row passes the end of the reply"));
    }
    rows.push_back(EntryOf(*row));
  }
  return rows;
}

}  // namespace

std::size_t EndpointTableHeader(EndpointFamily family) noexcept {
  switch (family) {
    case EndpointFamily::kTcp4:
      return offsetof(MIB_TCPTABLE_OWNER_MODULE, table);
    case EndpointFamily::kTcp6:
      return offsetof(MIB_TCP6TABLE_OWNER_MODULE, table);
    case EndpointFamily::kUdp4:
      return offsetof(MIB_UDPTABLE_OWNER_MODULE, table);
    case EndpointFamily::kUdp6:
      return offsetof(MIB_UDP6TABLE_OWNER_MODULE, table);
  }
  return 0;
}

std::size_t EndpointRowSize(EndpointFamily family) noexcept {
  switch (family) {
    case EndpointFamily::kTcp4:
      return sizeof(MIB_TCPROW_OWNER_MODULE);
    case EndpointFamily::kTcp6:
      return sizeof(MIB_TCP6ROW_OWNER_MODULE);
    case EndpointFamily::kUdp4:
      return sizeof(MIB_UDPROW_OWNER_MODULE);
    case EndpointFamily::kUdp6:
      return sizeof(MIB_UDP6ROW_OWNER_MODULE);
  }
  return 0;
}

Result<std::vector<EndpointEntry>> DecodeEndpointTable(EndpointFamily family,
                                                       std::span<const std::byte> reply) {
  const std::size_t header = EndpointTableHeader(family);
  switch (family) {
    case EndpointFamily::kTcp4:
      return DecodeRows<MIB_TCPROW_OWNER_MODULE>(reply, header);
    case EndpointFamily::kTcp6:
      return DecodeRows<MIB_TCP6ROW_OWNER_MODULE>(reply, header);
    case EndpointFamily::kUdp4:
      return DecodeRows<MIB_UDPROW_OWNER_MODULE>(reply, header);
    case EndpointFamily::kUdp6:
      return DecodeRows<MIB_UDP6ROW_OWNER_MODULE>(reply, header);
  }
  return std::unexpected(Invalid(L"endpoint table: unknown family"));
}

}  // namespace qi::native::detail
