#include "qi/native/testing/loopback_sockets.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <utility>
#include <vector>

#include "qi/native/endpoints.h"

namespace qi::native::testing {
namespace {

constexpr unsigned kByteBits = 8;
constexpr std::uint32_t kLowByte = 0xFF;
// INVALID_SOCKET: every bit set.
constexpr std::uintptr_t kNoSocket = ~std::uintptr_t{0};

[[nodiscard]] Error LastError(const wchar_t* operation) {
  return Error::Win32(static_cast<std::uint32_t>(WSAGetLastError()), operation);
}

// Winsock, started once for the process.
[[nodiscard]] Result<void> Started() {
  static const Result<Winsock> kWinsock = Winsock::Start();
  if (!kWinsock) {
    return std::unexpected(kWinsock.error());
  }
  return {};
}

[[nodiscard]] std::uint16_t Swapped(std::uint16_t port) noexcept {
  const std::uint32_t value = port;
  return static_cast<std::uint16_t>(((value & kLowByte) << kByteBits) | (value >> kByteBits));
}

// The loopback address of the family with `port`.
struct Address {
  sockaddr_storage storage{};
  int length = 0;
};

[[nodiscard]] Result<Address> LoopbackAddress(bool ipv6, std::uint16_t port) {
  Address address;
  if (ipv6) {
    sockaddr_in6 v6{};
    v6.sin6_family = AF_INET6;
    v6.sin6_port = Swapped(port);
    if (InetPtonW(AF_INET6, L"::1", &v6.sin6_addr) != 1) {
      return std::unexpected(LastError(L"InetPtonW(::1)"));
    }
    std::memcpy(&address.storage, &v6, sizeof(v6));
    address.length = static_cast<int>(sizeof(v6));
    return address;
  }
  sockaddr_in v4{};
  v4.sin_family = AF_INET;
  v4.sin_port = Swapped(port);
  if (InetPtonW(AF_INET, L"127.0.0.1", &v4.sin_addr) != 1) {
    return std::unexpected(LastError(L"InetPtonW(127.0.0.1)"));
  }
  std::memcpy(&address.storage, &v4, sizeof(v4));
  address.length = static_cast<int>(sizeof(v4));
  return address;
}

[[nodiscard]] const SOCKADDR* Generic(const Address& address) noexcept {
  return reinterpret_cast<const SOCKADDR*>(&address.storage);
}

}  // namespace

Result<LoopbackSocket> LoopbackSocket::Listen(bool ipv6) {
  if (Result<void> started = Started(); !started) {
    return std::unexpected(started.error());
  }
  const Result<Address> address = LoopbackAddress(ipv6, 0);
  if (!address) {
    return std::unexpected(address.error());
  }
  LoopbackSocket listener(socket(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP), ipv6);
  if (listener.socket_ == kNoSocket) {
    return std::unexpected(LastError(L"socket(SOCK_STREAM)"));
  }
  if (bind(listener.socket_, Generic(*address), address->length) != 0) {
    return std::unexpected(LastError(L"bind"));
  }
  if (listen(listener.socket_, SOMAXCONN) != 0) {
    return std::unexpected(LastError(L"listen"));
  }
  if (Result<void> port = listener.ReadPort(); !port) {
    return std::unexpected(port.error());
  }
  return listener;
}

Result<LoopbackSocket> LoopbackSocket::BindUdp(bool ipv6) {
  if (Result<void> started = Started(); !started) {
    return std::unexpected(started.error());
  }
  const Result<Address> address = LoopbackAddress(ipv6, 0);
  if (!address) {
    return std::unexpected(address.error());
  }
  LoopbackSocket bound(socket(ipv6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP), ipv6);
  if (bound.socket_ == kNoSocket) {
    return std::unexpected(LastError(L"socket(SOCK_DGRAM)"));
  }
  if (bind(bound.socket_, Generic(*address), address->length) != 0) {
    return std::unexpected(LastError(L"bind"));
  }
  if (Result<void> port = bound.ReadPort(); !port) {
    return std::unexpected(port.error());
  }
  return bound;
}

Result<std::pair<LoopbackSocket, LoopbackSocket>> LoopbackSocket::Connect(
    const LoopbackSocket& listener) {
  const Result<Address> address = LoopbackAddress(listener.ipv6_, listener.port_);
  if (!address) {
    return std::unexpected(address.error());
  }
  LoopbackSocket client(socket(listener.ipv6_ ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP),
                        listener.ipv6_);
  if (client.socket_ == kNoSocket) {
    return std::unexpected(LastError(L"socket(SOCK_STREAM)"));
  }
  // The listener's backlog completes the connection: neither call waits on another thread.
  if (connect(client.socket_, Generic(*address), address->length) != 0) {
    return std::unexpected(LastError(L"connect"));
  }
  LoopbackSocket server(accept(listener.socket_, nullptr, nullptr), listener.ipv6_);
  if (server.socket_ == kNoSocket) {
    return std::unexpected(LastError(L"accept"));
  }
  if (Result<void> port = client.ReadPort(); !port) {
    return std::unexpected(port.error());
  }
  if (Result<void> port = server.ReadPort(); !port) {
    return std::unexpected(port.error());
  }
  return std::pair<LoopbackSocket, LoopbackSocket>(std::move(client), std::move(server));
}

LoopbackSocket::LoopbackSocket(LoopbackSocket&& other) noexcept
    : socket_(std::exchange(other.socket_, kNoSocket)), ipv6_(other.ipv6_), port_(other.port_) {}

LoopbackSocket& LoopbackSocket::operator=(LoopbackSocket&& other) noexcept {
  if (this != &other) {
    Close();
    socket_ = std::exchange(other.socket_, kNoSocket);
    ipv6_ = other.ipv6_;
    port_ = other.port_;
  }
  return *this;
}

LoopbackSocket::~LoopbackSocket() { Close(); }

Result<void> LoopbackSocket::ShutdownSend() const {
  if (shutdown(socket_, SD_SEND) != 0) {
    return std::unexpected(LastError(L"shutdown(SD_SEND)"));
  }
  return {};
}

Result<void> LoopbackSocket::SendAll(std::span<const std::byte> data) const {
  while (!data.empty()) {
    const int chunk = static_cast<int>(std::min<std::size_t>(data.size(), INT_MAX));
    const int sent = send(socket_, reinterpret_cast<const char*>(data.data()), chunk, 0);
    if (sent == SOCKET_ERROR) {
      return std::unexpected(LastError(L"send"));
    }
    data = data.subspan(static_cast<std::size_t>(sent));
  }
  return {};
}

Result<void> LoopbackSocket::ReceiveAll(std::size_t size) const {
  std::vector<char> buffer(std::min<std::size_t>(size, INT_MAX));
  while (size > 0) {
    const int chunk = static_cast<int>(std::min(size, buffer.size()));
    const int received = recv(socket_, buffer.data(), chunk, 0);
    if (received == SOCKET_ERROR) {
      return std::unexpected(LastError(L"recv"));
    }
    if (received == 0) {
      return std::unexpected(Error::Win32(ERROR_HANDLE_EOF, L"recv: the peer closed"));
    }
    size -= static_cast<std::size_t>(received);
  }
  return {};
}

Result<void> LoopbackSocket::SendTo(const LoopbackSocket& peer,
                                    std::span<const std::byte> data) const {
  const Result<Address> address = LoopbackAddress(ipv6_, peer.port_);
  if (!address) {
    return std::unexpected(address.error());
  }
  const int sent = sendto(socket_, reinterpret_cast<const char*>(data.data()),
                          static_cast<int>(data.size()), 0, Generic(*address), address->length);
  if (sent == SOCKET_ERROR) {
    return std::unexpected(LastError(L"sendto"));
  }
  return {};
}

Result<std::size_t> LoopbackSocket::ReceiveFrom(std::size_t capacity) const {
  std::vector<char> buffer(capacity);
  const int received =
      recvfrom(socket_, buffer.data(), static_cast<int>(buffer.size()), 0, nullptr, nullptr);
  if (received == SOCKET_ERROR) {
    return std::unexpected(LastError(L"recvfrom"));
  }
  return static_cast<std::size_t>(received);
}

void LoopbackSocket::Close() noexcept {
  if (socket_ != kNoSocket) {
    closesocket(std::exchange(socket_, kNoSocket));
  }
}

Result<void> LoopbackSocket::ReadPort() {
  sockaddr_storage storage{};
  int length = static_cast<int>(sizeof(storage));
  if (getsockname(socket_, reinterpret_cast<SOCKADDR*>(&storage), &length) != 0) {
    return std::unexpected(LastError(L"getsockname"));
  }
  if (storage.ss_family == AF_INET6) {
    sockaddr_in6 v6{};
    std::memcpy(&v6, &storage, sizeof(v6));
    port_ = Swapped(v6.sin6_port);
  } else {
    sockaddr_in v4{};
    std::memcpy(&v4, &storage, sizeof(v4));
    port_ = Swapped(v4.sin_port);
  }
  return {};
}

}  // namespace qi::native::testing
