#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/expected.h"

namespace qi::native {

// The four endpoint tables: GetExtendedTcpTable with TCP_TABLE_OWNER_MODULE_ALL and
// GetExtendedUdpTable with UDP_TABLE_OWNER_MODULE, each for AF_INET and AF_INET6.
enum class EndpointFamily : std::uint8_t { kTcp4, kTcp6, kUdp4, kUdp6 };
inline constexpr std::size_t kEndpointFamilyCount = 4;

inline constexpr std::size_t kIpAddressBytes = 16;

// An address and port of a table row. The address bytes are in network order, an IPv4 address in
// the first four; the port is in host order.
struct IpEndpoint {
  bool ipv6 = false;
  std::array<std::uint8_t, kIpAddressBytes> address{};
  std::uint32_t scope_id = 0;  // IPv6 only.
  std::uint16_t port = 0;

  friend bool operator==(const IpEndpoint&, const IpEndpoint&) = default;
};

// The words of a row's OwningModuleInfo, which the owner lookup takes back.
inline constexpr std::size_t kOwnerInfoWords = 16;

// One row of an endpoint table.
struct EndpointEntry {
  EndpointFamily family = EndpointFamily::kTcp4;
  IpEndpoint local{};
  IpEndpoint remote{};            // All zero for UDP.
  std::uint32_t state = 0;        // MIB_TCP_STATE, 1 to 12; 0 for UDP.
  std::uint32_t pid = 0;          // 0 for a TCP connection in TIME_WAIT.
  std::uint64_t create_time = 0;  // liCreateTimestamp, FILETIME units; 0 when the row has none.
  std::array<std::uint64_t, kOwnerInfoWords> owner_info{};

  friend bool operator==(const EndpointEntry&, const EndpointEntry&) = default;
};

struct EndpointTable {
  std::vector<EndpointEntry> rows{};
  std::size_t calls = 0;  // Table calls made: more than one when the buffer grew.
};

inline constexpr std::size_t kFirstEndpointBuffer = std::size_t{64} << 10U;
inline constexpr std::size_t kMaxEndpointBuffer = std::size_t{64} << 20U;

// Reads one table into a buffer of `first_buffer` bytes (at least 1). On ERROR_INSUFFICIENT_BUFFER
// the buffer grows to the size the call reports plus an eighth, or doubles, up to
// kMaxEndpointBuffer, and the call runs again. Fails with the call's error, with
// ERROR_INSUFFICIENT_BUFFER past the limit, or with ERROR_INVALID_DATA when the reply's row count
// passes its end. Blocks briefly in the TCP/IP driver: call it on a worker.
[[nodiscard]] Result<EndpointTable> ReadEndpointTable(
    EndpointFamily family, std::size_t first_buffer = kFirstEndpointBuffer);

// GetOwnerModuleFrom*Entry with TCPIP_OWNER_MODULE_INFO_BASIC. For a socket a service opened in a
// shared process, `name` is the service name.
struct OwnerModule {
  std::wstring name{};
  std::wstring path{};

  friend bool operator==(const OwnerModule&, const OwnerModule&) = default;
};

// The owner module of `entry`, a row ReadEndpointTable returned. Fails with the call's error, which
// is ERROR_ACCESS_DENIED or ERROR_PARTIAL_COPY for another account's process without
// administrator rights, and ERROR_NOT_FOUND for a socket that has closed. Opens the owner process.
[[nodiscard]] Result<OwnerModule> ReadOwnerModule(const EndpointEntry& entry);

// Winsock 2.2 started (WSAStartup) for the life of this owner and cleaned up (WSACleanup) after
// it. Move-only; a moved-from owner cleans up nothing.
class Winsock {
 public:
  // Fails with WSAStartup's error.
  [[nodiscard]] static Result<Winsock> Start();

  Winsock(Winsock&& other) noexcept;
  Winsock& operator=(Winsock&& other) noexcept;
  Winsock(const Winsock&) = delete;
  Winsock& operator=(const Winsock&) = delete;
  ~Winsock();

 private:
  Winsock() noexcept = default;
  bool started_ = false;
};

inline constexpr std::uint32_t kHostNotFound = 11001;  // WSAHOST_NOT_FOUND

// The host name of `address` (GetNameInfoW with NI_NAMEREQD). Microsoft's Windows SDK team gives
// the order: the hosts file, DNS, then a NetBIOS request to the address itself. Use it only for an
// address of the own network. The name is the choice of whoever answers. The port plays no part.
// Needs a started Winsock.
// Blocks until the resolver answers and cannot be canceled. Fails with the resolver's error,
// kHostNotFound when there is no name.
[[nodiscard]] Result<std::wstring> LookUpHostName(const IpEndpoint& address);

// The host name of `address` from the hosts file, the DNS cache or a DNS server (DnsQueryEx for its
// PTR record, with DNS_QUERY_NO_NETBT and DNS_QUERY_NO_MULTICAST): the address itself is sent
// nothing. The name is the choice of whoever answers. Blocks until the answer, `bound` or `stop`;
// the last two cancel the query and fail with WAIT_TIMEOUT and ERROR_CANCELLED. Fails with the DNS
// error when there is no name. Needs no Winsock.
[[nodiscard]] Result<std::wstring> QueryDnsHostName(const IpEndpoint& address,
                                                    std::chrono::milliseconds bound,
                                                    const std::stop_token& stop);

// The service name of `port` in the local services database (GetNameInfoW with no host buffer,
// NI_DGRAM for UDP): empty when the database has none. Needs a started Winsock. Sends no request.
[[nodiscard]] Result<std::wstring> PortServiceName(std::uint16_t port, bool udp);

}  // namespace qi::native
