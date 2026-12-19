#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "qi/common/expected.h"

// Loopback sockets for the endpoint tests: listeners, connected pairs and UDP sockets on 127.0.0.1
// or ::1 with ephemeral ports. Winsock starts at the first use and stays started for the process.
// Linked by test executables only (qi::native_testing).
namespace qi::native::testing {

// One socket, closed (closesocket) on destruction. Move-only.
class LoopbackSocket {
 public:
  // A TCP socket listening on the loopback address of the family, port 0. Fails with the Winsock
  // error; WSAEADDRNOTAVAIL for ::1 where IPv6 is off.
  [[nodiscard]] static Result<LoopbackSocket> Listen(bool ipv6);
  // A UDP socket bound to the loopback address of the family, port 0.
  [[nodiscard]] static Result<LoopbackSocket> BindUdp(bool ipv6);
  // A client connected to `listener` and the server side it accepted, in that order.
  [[nodiscard]] static Result<std::pair<LoopbackSocket, LoopbackSocket>> Connect(
      const LoopbackSocket& listener);

  LoopbackSocket(LoopbackSocket&& other) noexcept;
  LoopbackSocket& operator=(LoopbackSocket&& other) noexcept;
  LoopbackSocket(const LoopbackSocket&) = delete;
  LoopbackSocket& operator=(const LoopbackSocket&) = delete;
  ~LoopbackSocket();

  // shutdown(SD_SEND): the half close that moves the connection's state.
  [[nodiscard]] Result<void> ShutdownSend() const;
  // TCP: send until every byte of `data` is sent.
  [[nodiscard]] Result<void> SendAll(std::span<const std::byte> data) const;
  // TCP: recv until `size` bytes have arrived; ERROR_HANDLE_EOF when the peer closes first.
  [[nodiscard]] Result<void> ReceiveAll(std::size_t size) const;
  // UDP: one datagram to `peer`'s port on the loopback address of this socket's family.
  [[nodiscard]] Result<void> SendTo(const LoopbackSocket& peer,
                                    std::span<const std::byte> data) const;
  // UDP: one datagram of at most `capacity` bytes; its size.
  [[nodiscard]] Result<std::size_t> ReceiveFrom(std::size_t capacity) const;
  void Close() noexcept;

  [[nodiscard]] std::uint16_t port() const noexcept { return port_; }
  [[nodiscard]] bool ipv6() const noexcept { return ipv6_; }

 private:
  LoopbackSocket(std::uintptr_t socket, bool ipv6) noexcept : socket_(socket), ipv6_(ipv6) {}
  // Reads port_ from getsockname.
  [[nodiscard]] Result<void> ReadPort();

  std::uintptr_t socket_;  // A SOCKET.
  bool ipv6_ = false;
  std::uint16_t port_ = 0;
};

}  // namespace qi::native::testing
