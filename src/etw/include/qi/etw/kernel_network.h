#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <utility>

#include "qi/common/expected.h"
#include "qi/etw/schema_cache.h"
#include "qi/etw/session.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {

// Microsoft-Windows-Kernel-Network {7DD42A49-5329-4832-8DFD-43D979153A88}.
inline constexpr native::Guid kKernelNetworkProvider{
    .data1 = 0x7DD42A49,
    .data2 = 0x5329,
    .data3 = 0x4832,
    .data4 = {0x8D, 0xFD, 0x43, 0xD9, 0x79, 0x15, 0x3A, 0x88}};
// KERNEL_NETWORK_KEYWORD_IPV4 (0x10) and KERNEL_NETWORK_KEYWORD_IPV6 (0x20).
inline constexpr std::uint64_t kKernelNetworkKeywords = 0x30;
inline constexpr std::uint8_t kTraceLevelVerbose = 5;

// The Network tab's session: kind "network", Kernel-Network at the verbose level, both keywords,
// with the system's buffer and flush settings.
[[nodiscard]] SessionSpec KernelNetworkSession();

enum class NetworkProtocol : std::uint8_t { kTcp, kUdp };
enum class NetworkDirection : std::uint8_t { kSend, kReceive };

inline constexpr std::size_t kNetworkAddressBytes = 16;

// One send or receive, seen from the process that made it.
struct NetworkEvent {
  NetworkProtocol protocol = NetworkProtocol::kTcp;
  NetworkDirection direction = NetworkDirection::kSend;
  bool ipv6 = false;
  // Network-order bytes; an IPv4 address in the first four.
  std::array<std::uint8_t, kNetworkAddressBytes> local_address{};
  std::uint16_t local_port = 0;  // Host order.
  std::array<std::uint8_t, kNetworkAddressBytes> remote_address{};
  std::uint16_t remote_port = 0;
  std::uint32_t pid = 0;
  std::uint32_t size = 0;  // Payload bytes; 0 for some receive events inside a TCP transfer.

  friend bool operator==(const NetworkEvent&, const NetworkEvent&) = default;
};

// Decodes Kernel-Network's eight data events (version 0 measured; another version decodes when
// its layout passes the same check): TCP send and receive (10, 11; IPv6 26, 27) and UDP send and
// receive (42, 43; IPv6 58, 59). Each starts with PID (4 bytes), size (4), daddr and saddr (4 or
// 16 each), dport and sport (2 each, network order). A TCP event's saddr and sport are the
// process's own end, send or receive; a UDP receive's are the sender's, its own end being daddr
// and dport (Observed on loopback and on a LAN).
//
// Every payload is walked by its TDH layout through PayloadReader; a layout that places those six
// fields anywhere else is an error, never a guess.
class KernelNetworkDecoder {
 public:
  // `schemas` outlives the decoder.
  explicit KernelNetworkDecoder(SchemaCache& schemas) : schemas_(&schemas) {}

  // nullopt for any other provider or event id. Call it during the event's callback.
  [[nodiscard]] Result<std::optional<NetworkEvent>> Decode(const native::EtwEvent& event);

  // Decode with `layout` in place of the schema lookup; the provider is not checked.
  [[nodiscard]] static Result<std::optional<NetworkEvent>> Decode(
      std::uint16_t id, const native::EtwLayout& layout, std::span<const std::byte> payload,
      std::size_t pointer_size);

 private:
  SchemaCache* schemas_;
};

}  // namespace qi::etw
