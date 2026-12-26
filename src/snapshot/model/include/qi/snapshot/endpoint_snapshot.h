#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/process_key.h"

namespace qi::snapshot {

enum class Protocol : std::uint8_t { kTcp, kUdp };

inline constexpr std::size_t kIpBytes = 16;

// An IP address: network-order bytes, an IPv4 address in the first four.
struct IpAddress {
  bool ipv6 = false;
  std::array<std::uint8_t, kIpBytes> bytes{};
  std::uint32_t scope_id = 0;  // The IPv6 zone; 0 for none.

  friend auto operator<=>(const IpAddress&, const IpAddress&) = default;
};

// The TCP states in MIB_TCP_STATE order; kNone for a UDP row and a value outside them.
enum class TcpState : std::uint8_t {
  kNone,
  kClosed,
  kListen,
  kSynSent,
  kSynReceived,
  kEstablished,
  kFinWait1,
  kFinWait2,
  kCloseWait,
  kClosing,
  kLastAck,
  kTimeWait,
  kDeleteTcb,
};
inline constexpr std::size_t kTcpStateCount = 13;

// The four tables an endpoint snapshot reads.
enum class EndpointFamily : std::uint8_t { kTcp4, kTcp6, kUdp4, kUdp6 };
inline constexpr std::size_t kEndpointFamilyCount = 4;

// One TCP or UDP endpoint.
struct EndpointRow {
  Protocol protocol = Protocol::kTcp;
  IpAddress local_address{};
  std::uint16_t local_port = 0;
  IpAddress remote_address{};  // Unspecified, port 0, for UDP and a listener.
  std::uint16_t remote_port = 0;
  TcpState state = TcpState::kNone;
  std::uint32_t pid = 0;      // 0 for a TIME_WAIT row with no earlier row (EndpointSnapshotter).
  std::uint64_t created = 0;  // The socket's creation time, FILETIME units; 0 when unknown.
  // The process of `pid`; nullopt for PID 0, for an exited owner and when the process list failed.
  std::optional<ProcessKey> owner{};
  std::wstring process_name{};  // Empty without `owner`.
  // No process of `pid` was created at or before the socket: the socket's process has exited and
  // its PID is free or reused.
  bool owner_exited = false;
  // The owner module's name (GetOwnerModuleFrom*Entry): the service name for a socket of a shared
  // service process. Empty when the lookup failed.
  std::wstring service{};

  friend bool operator==(const EndpointRow&, const EndpointRow&) = default;
};

[[nodiscard]] inline EndpointFamily FamilyOf(const EndpointRow& row) noexcept {
  if (row.protocol == Protocol::kTcp) {
    return row.local_address.ipv6 ? EndpointFamily::kTcp6 : EndpointFamily::kTcp4;
  }
  return row.local_address.ipv6 ? EndpointFamily::kUdp6 : EndpointFamily::kUdp4;
}

struct EndpointKey {
  Protocol protocol = Protocol::kTcp;
  IpAddress local_address{};
  std::uint16_t local_port = 0;
  IpAddress remote_address{};
  std::uint16_t remote_port = 0;
  std::uint32_t pid = 0;

  friend auto operator<=>(const EndpointKey&, const EndpointKey&) = default;
};

// The key that identifies an endpoint across snapshots: protocol, local and remote address and
// port, and the PID of a listener or a UDP socket. A TCP connection's key has PID 0: its TIME_WAIT
// row reads PID 0 (Observed), and two connections never hold one four-tuple at once, since Windows
// refuses a connection on a four-tuple in TIME_WAIT (10048, Observed). The state is not in the key,
// so a TCP state change, TIME_WAIT included, is a changed row. Every comparison of endpoints across
// snapshots goes through KeyOf and SameSocket, so a change of the rule is a change here alone.
[[nodiscard]] inline EndpointKey KeyOf(const EndpointRow& row) noexcept {
  const bool connection = row.protocol == Protocol::kTcp && row.state != TcpState::kListen;
  return {.protocol = row.protocol,
          .local_address = row.local_address,
          .local_port = row.local_port,
          .remote_address = row.remote_address,
          .remote_port = row.remote_port,
          .pid = connection ? 0U : row.pid};
}

// Whether two rows of one key are one socket: not when both creation times are known and differ, as
// when a process that reused the PID opened the same addresses, and not when `prev` is a TCP row in
// TIME_WAIT and `next` is in another state: no socket leaves TIME_WAIT for a live state, so `next`
// is a new connection on the four-tuple. The earlier is then closed and the later new. A TIME_WAIT
// row's creation time reads 0 (unknown), so it pairs with the connection it follows.
[[nodiscard]] inline bool SameSocket(const EndpointRow& prev, const EndpointRow& next) noexcept {
  if (prev.protocol == Protocol::kTcp && prev.state == TcpState::kTimeWait &&
      next.state != TcpState::kTimeWait) {
    return false;
  }
  return prev.created == 0 || next.created == 0 || prev.created == next.created;
}

// One row of a snapshot: its key and creation time. One key can hold several sockets at once (UDP
// sockets sharing a port with SO_REUSEADDR), so rows are sorted, diffed and marked by this.
struct EndpointId {
  EndpointKey key{};
  std::uint64_t created = 0;

  friend auto operator<=>(const EndpointId&, const EndpointId&) = default;
};

[[nodiscard]] inline EndpointId IdOf(const EndpointRow& row) noexcept {
  return {.key = KeyOf(row), .created = row.created};
}

// A table that could not be read. Its rows are absent from the snapshot, and Diff neither closes
// nor adds them.
struct FamilyFailure {
  EndpointFamily family = EndpointFamily::kTcp4;
  Error error;

  friend bool operator==(const FamilyFailure&, const FamilyFailure&) = default;
};

// The service name of a port, from the local services database.
struct PortName {
  Protocol protocol = Protocol::kTcp;
  std::uint16_t port = 0;
  std::wstring name{};

  friend bool operator==(const PortName&, const PortName&) = default;
};

// The named ports of a snapshot, sorted by protocol, then port; a port the database does not name
// is absent.
using PortNames = std::vector<PortName>;

// The name of `port` in `names`; null when it has none.
[[nodiscard]] inline const std::wstring* FindPortName(const PortNames& names, Protocol protocol,
                                                      std::uint16_t port) {
  const auto found = std::ranges::lower_bound(
      names, std::pair(protocol, port), {},
      [](const PortName& name) { return std::pair(name.protocol, name.port); });
  return found != names.end() && found->protocol == protocol && found->port == port ? &found->name
                                                                                    : nullptr;
}

struct EndpointSnapshot {
  std::uint64_t sequence = 0;  // Grows with each snapshot of one snapshotter.
  std::chrono::system_clock::time_point taken{};
  std::vector<EndpointRow> rows{};  // Sorted by IdOf.
  std::vector<FamilyFailure> failures{};
  std::optional<Error> owners_failure{};  // The process list failed: no row has an owner.
  PortNames port_names{};

  [[nodiscard]] bool Failed(EndpointFamily family) const noexcept {
    return std::ranges::any_of(
        failures, [family](const FamilyFailure& failure) { return failure.family == family; });
  }
};

// Rows by IdOf: `added` and `changed` of next, `closed` of prev.
struct EndpointDiff {
  std::vector<EndpointId> added{};    // In next only, or another socket under a key of prev.
  std::vector<EndpointId> closed{};   // In prev only, or replaced under its key.
  std::vector<EndpointId> changed{};  // One TCP socket in both, its state changed. UDP: never.
};

// Pairs the rows of each key that SameSocket allows: equal creation times first, then a row whose
// time is unknown with the first unpaired row of the other side. Each list sorted, with an id once
// per row: two sockets of one key with equal times give it twice. Two unknown times pair in the
// first pass, so a key holding known and unknown times can report one socket closed and new. A row
// of a table that failed in either snapshot is in no list.
[[nodiscard]] EndpointDiff Diff(const EndpointSnapshot& prev, const EndpointSnapshot& next);

namespace detail {

inline constexpr std::size_t kIpv6Words = 8;
inline constexpr std::size_t kMappedPrefixWords = 5;  // ::ffff:a.b.c.d: five zero words, then ffff.
inline constexpr std::uint16_t kMappedMarker = 0xFFFF;
inline constexpr std::size_t kMappedV4Offset = 12;
inline constexpr std::uint8_t kLoopbackNet = 127;
inline constexpr unsigned kByteBits = 8;

[[nodiscard]] inline std::array<std::uint16_t, kIpv6Words> WordsOf(const IpAddress& address) {
  std::array<std::uint16_t, kIpv6Words> words{};
  for (std::size_t i = 0; i < kIpv6Words; ++i) {
    words.at(i) = static_cast<std::uint16_t>((address.bytes.at(2 * i) << kByteBits) |
                                             address.bytes.at((2 * i) + 1));
  }
  return words;
}

[[nodiscard]] inline bool IsMapped(const std::array<std::uint16_t, kIpv6Words>& words) {
  return std::ranges::all_of(std::span(words).first(kMappedPrefixWords),
                             [](std::uint16_t word) { return word == 0; }) &&
         words.at(kMappedPrefixWords) == kMappedMarker;
}

// The IPv4 address at `offset` of `address`'s bytes: unspecified or loopback (127.0.0.0/8).
[[nodiscard]] inline bool IsLocalV4(const IpAddress& address, std::size_t offset) {
  const bool unspecified = address.bytes.at(offset) == 0 && address.bytes.at(offset + 1) == 0 &&
                           address.bytes.at(offset + 2) == 0 && address.bytes.at(offset + 3) == 0;
  return unspecified || address.bytes.at(offset) == kLoopbackNet;
}

// The IPv4 address at `offset` of `address`'s bytes: 10/8, 172.16/12, 192.168/16 or 169.254/16.
[[nodiscard]] inline bool IsOwnNetworkV4(const IpAddress& address, std::size_t offset) {
  constexpr std::uint8_t kPrivate10 = 10;
  constexpr std::uint8_t kPrivate172 = 172;
  constexpr unsigned kPrivate172Mask = 0xF0;
  constexpr unsigned kPrivate172Second = 16;
  constexpr std::uint8_t kPrivate192 = 192;
  constexpr std::uint8_t kPrivate192Second = 168;
  constexpr std::uint8_t kLinkLocal = 169;
  constexpr std::uint8_t kLinkLocalSecond = 254;
  const std::uint8_t first = address.bytes.at(offset);
  const std::uint8_t second = address.bytes.at(offset + 1);
  return first == kPrivate10 ||
         (first == kPrivate172 && (second & kPrivate172Mask) == kPrivate172Second) ||
         (first == kPrivate192 && second == kPrivate192Second) ||
         (first == kLinkLocal && second == kLinkLocalSecond);
}

[[nodiscard]] inline std::wstring V4Text(const IpAddress& address, std::size_t offset) {
  return std::format(L"{}.{}.{}.{}", address.bytes.at(offset), address.bytes.at(offset + 1),
                     address.bytes.at(offset + 2), address.bytes.at(offset + 3));
}

}  // namespace detail

// Whether a name lookup of `address` is ever sent: never for an unspecified or a loopback address,
// IPv4-mapped ones included.
[[nodiscard]] inline bool IsLookedUp(const IpAddress& address) {
  if (!address.ipv6) {
    return !detail::IsLocalV4(address, 0);
  }
  const std::array<std::uint16_t, detail::kIpv6Words> words = detail::WordsOf(address);
  if (detail::IsMapped(words)) {
    return !detail::IsLocalV4(address, detail::kMappedV4Offset);
  }
  const bool zero_head = std::ranges::all_of(std::span(words).first(detail::kIpv6Words - 1),
                                             [](std::uint16_t word) { return word == 0; });
  return !(zero_head && words.back() <= 1);  // :: and ::1.
}

// Whether `address` is by its range one of the user's own network: private or link-local IPv4,
// unique local (fc00::/7) or link-local (fe80::/10) IPv6, and an IPv4-mapped address by its IPv4
// part. Every other address counts as public:
// - Shared address space (100.64.0.0/10, RFC 6598) is the Internet provider's: its hosts can be
//   other customers.
// - A global address of a computer on the same subnet: no adapter's prefix is read.
[[nodiscard]] inline bool IsOwnNetwork(const IpAddress& address) {
  constexpr unsigned kUniqueLocalMask = 0xFE00;
  constexpr unsigned kUniqueLocal = 0xFC00;
  constexpr unsigned kLinkLocalMask = 0xFFC0;
  constexpr unsigned kLinkLocal = 0xFE80;
  if (!address.ipv6) {
    return detail::IsOwnNetworkV4(address, 0);
  }
  const std::array<std::uint16_t, detail::kIpv6Words> words = detail::WordsOf(address);
  if (detail::IsMapped(words)) {
    return detail::IsOwnNetworkV4(address, detail::kMappedV4Offset);
  }
  return (words.front() & kUniqueLocalMask) == kUniqueLocal ||
         (words.front() & kLinkLocalMask) == kLinkLocal;
}

// Whether `address` is loopback: 127.0.0.0/8, ::1, or IPv4-mapped 127.0.0.0/8.
[[nodiscard]] inline bool IsLoopback(const IpAddress& address) {
  if (!address.ipv6) {
    return address.bytes.at(0) == detail::kLoopbackNet;
  }
  const std::array<std::uint16_t, detail::kIpv6Words> words = detail::WordsOf(address);
  if (detail::IsMapped(words)) {
    return address.bytes.at(detail::kMappedV4Offset) == detail::kLoopbackNet;
  }
  return std::ranges::all_of(std::span(words).first(detail::kIpv6Words - 1),
                             [](std::uint16_t word) { return word == 0; }) &&
         words.back() == 1;
}

// `address` as text, without brackets: dotted IPv4; IPv6 in the RFC 5952 form (lower case, the
// longest run of two or more zero words as ::, the first of equal runs), an IPv4-mapped address
// as ::ffff:a.b.c.d, and a zone as %<scope>.
[[nodiscard]] inline std::wstring AddressText(const IpAddress& address) {
  if (!address.ipv6) {
    return detail::V4Text(address, 0);
  }
  const std::array<std::uint16_t, detail::kIpv6Words> words = detail::WordsOf(address);
  std::wstring text;
  if (detail::IsMapped(words)) {
    text = L"::ffff:" + detail::V4Text(address, detail::kMappedV4Offset);
  } else {
    std::size_t best_start = detail::kIpv6Words;
    std::size_t best_length = 1;  // A run must be longer to be written as ::.
    for (std::size_t i = 0; i < detail::kIpv6Words;) {
      std::size_t end = i;
      while (end < detail::kIpv6Words && words.at(end) == 0) {
        ++end;
      }
      if (end - i > best_length) {
        best_start = i;
        best_length = end - i;
      }
      i = end > i ? end : i + 1;
    }
    for (std::size_t i = 0; i < detail::kIpv6Words;) {
      if (i == best_start) {
        text += L"::";
        i += best_length;
        continue;
      }
      if (!text.empty() && !text.ends_with(L':')) {
        text += L':';
      }
      text += std::format(L"{:x}", words.at(i));
      ++i;
    }
  }
  if (address.scope_id != 0) {
    text += std::format(L"%{}", address.scope_id);
  }
  return text;
}

}  // namespace qi::snapshot
