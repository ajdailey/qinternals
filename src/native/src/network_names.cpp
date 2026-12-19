// Winsock's owner and the two GetNameInfoW lookups of endpoints.h.

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "qi/native/endpoints.h"

namespace qi::native {
namespace {

constexpr unsigned kByteBits = 8;
constexpr std::uint32_t kLowByte = 0xFF;
constexpr WORD kWinsockVersion = 0x0202;  // 2.2

// A port in network order.
[[nodiscard]] USHORT NetworkPort(std::uint16_t port) noexcept {
  const std::uint32_t value = port;
  return static_cast<USHORT>(((value & kLowByte) << kByteBits) | (value >> kByteBits));
}

// GetNameInfoW over `endpoint` as a sockaddr_in or sockaddr_in6.
template <typename Call>
[[nodiscard]] INT WithSocketAddress(const IpEndpoint& endpoint, Call call) {
  if (endpoint.ipv6) {
    sockaddr_in6 address{};
    address.sin6_family = AF_INET6;
    address.sin6_port = NetworkPort(endpoint.port);
    std::memcpy(&address.sin6_addr, endpoint.address.data(), sizeof(address.sin6_addr));
    // sin6_scope_id is a member of an anonymous union: written as bytes.
    const std::uint32_t scope = endpoint.scope_id;
    std::memcpy(std::as_writable_bytes(std::span(&address, 1))
                    .subspan(offsetof(sockaddr_in6, sin6_scope_id))
                    .data(),
                &scope, sizeof(scope));
    return call(reinterpret_cast<const SOCKADDR*>(&address),
                static_cast<socklen_t>(sizeof(address)));
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = NetworkPort(endpoint.port);
  std::memcpy(&address.sin_addr, endpoint.address.data(), sizeof(address.sin_addr));
  return call(reinterpret_cast<const SOCKADDR*>(&address), static_cast<socklen_t>(sizeof(address)));
}

}  // namespace

Result<Winsock> Winsock::Start() {
  WSADATA data{};
  const int status = WSAStartup(kWinsockVersion, &data);
  if (status != 0) {
    return std::unexpected(Error::Win32(static_cast<std::uint32_t>(status), L"WSAStartup"));
  }
  Winsock owner;
  owner.started_ = true;
  return owner;
}

Winsock::Winsock(Winsock&& other) noexcept : started_(std::exchange(other.started_, false)) {}

Winsock& Winsock::operator=(Winsock&& other) noexcept {
  if (this != &other) {
    if (started_) {
      WSACleanup();
    }
    started_ = std::exchange(other.started_, false);
  }
  return *this;
}

Winsock::~Winsock() {
  if (started_) {
    WSACleanup();
  }
}

Result<std::wstring> LookUpHostName(const IpEndpoint& address) {
  std::vector<wchar_t> host(NI_MAXHOST, L'\0');
  const INT status = WithSocketAddress(address, [&host](const SOCKADDR* socket, socklen_t length) {
    return GetNameInfoW(socket, length, host.data(), static_cast<DWORD>(host.size()), nullptr, 0,
                        NI_NAMEREQD);
  });
  if (status != 0) {
    const int error = WSAGetLastError();
    return std::unexpected(
        Error::Win32(static_cast<std::uint32_t>(error != 0 ? error : status), L"GetNameInfoW"));
  }
  return std::wstring(host.data());
}

Result<std::wstring> PortServiceName(std::uint16_t port, bool udp) {
  std::vector<wchar_t> service(NI_MAXSERV, L'\0');
  const IpEndpoint loopback{.ipv6 = false, .address = {}, .scope_id = 0, .port = port};
  const INT status =
      WithSocketAddress(loopback, [&service, udp](const SOCKADDR* socket, socklen_t length) {
        return GetNameInfoW(socket, length, nullptr, 0, service.data(),
                            static_cast<DWORD>(service.size()), udp ? NI_DGRAM : 0);
      });
  if (status != 0) {
    const int error = WSAGetLastError();
    return std::unexpected(Error::Win32(static_cast<std::uint32_t>(error != 0 ? error : status),
                                        L"GetNameInfoW(service)"));
  }
  std::wstring name(service.data());
  // A port the database does not name comes back as its number.
  if (std::ranges::all_of(name, [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
    name.clear();
  }
  return name;
}

}  // namespace qi::native
