#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "qi/etw/kernel_network.h"
#include "qi/native/etw_calls.h"

namespace qi::etw::test_payloads {

inline constexpr std::uint16_t kTcpSend4 = 10;
inline constexpr std::uint16_t kTcpReceive4 = 11;
inline constexpr std::uint16_t kTcpSend6 = 26;
inline constexpr std::uint16_t kTcpReceive6 = 27;
inline constexpr std::uint16_t kUdpSend4 = 42;
inline constexpr std::uint16_t kUdpReceive4 = 43;
inline constexpr std::uint16_t kUdpSend6 = 58;
inline constexpr std::uint16_t kUdpReceive6 = 59;
inline constexpr std::size_t kPointerBytes = 8;

[[nodiscard]] inline bool IsIpv6(std::uint16_t id) noexcept {
  return id == kTcpSend6 || id == kTcpReceive6 || id == kUdpSend6 || id == kUdpReceive6;
}

[[nodiscard]] inline bool IsTcpSend(std::uint16_t id) noexcept {
  return id == kTcpSend4 || id == kTcpSend6;
}

[[nodiscard]] inline native::EtwField Field(const wchar_t* name, std::uint16_t type) {
  native::EtwField field;
  field.name = name;
  field.in_type = type;
  return field;
}

// An IPv6 address field: 16 bytes of binary.
[[nodiscard]] inline native::EtwField Ipv6Field(const wchar_t* name) {
  constexpr std::uint16_t kIpv6Length = 16;
  native::EtwField field = Field(name, native::etw_in_type::kBinary);
  field.length = kIpv6Length;
  return field;
}

// The layout TDH gives event `id`: the six fields the decoder reads, then startime and endtime
// for a TCP send, then seqnum and connid.
[[nodiscard]] inline native::EtwLayout ManifestLayout(std::uint16_t id) {
  namespace in = native::etw_in_type;
  const bool ipv6 = IsIpv6(id);
  native::EtwLayout layout;
  layout.fields.push_back(Field(L"PID", in::kUInt32));
  layout.fields.push_back(Field(L"size", in::kUInt32));
  for (const wchar_t* name : {L"daddr", L"saddr"}) {
    layout.fields.push_back(ipv6 ? Ipv6Field(name) : Field(name, in::kUInt32));
  }
  layout.fields.push_back(Field(L"dport", in::kUInt16));
  layout.fields.push_back(Field(L"sport", in::kUInt16));
  if (IsTcpSend(id)) {
    layout.fields.push_back(Field(L"startime", in::kUInt32));
    layout.fields.push_back(Field(L"endtime", in::kUInt32));
  }
  layout.fields.push_back(Field(L"seqnum", in::kUInt32));
  layout.fields.push_back(Field(L"connid", in::kPointer));
  return layout;
}

// A payload of event `id`, in the field order of ManifestLayout, the source and destination as
// given.
struct WireFields {
  std::uint32_t pid = 0;
  std::uint32_t size = 0;
  std::array<std::uint8_t, kNetworkAddressBytes> daddr{};
  std::array<std::uint8_t, kNetworkAddressBytes> saddr{};
  std::uint16_t dport = 0;
  std::uint16_t sport = 0;
};

[[nodiscard]] inline std::vector<std::byte> Payload(std::uint16_t id, const WireFields& wire) {
  constexpr unsigned kByteBits = 8;
  constexpr std::uint32_t kLowByte = 0xFF;
  constexpr std::size_t kIpv4Bytes = 4;
  constexpr std::size_t kTrailerBytes = 4 + kPointerBytes;  // seqnum, connid.
  constexpr std::size_t kTimesBytes = 8;                    // startime, endtime.
  std::vector<std::byte> bytes;
  const auto little = [&bytes](std::uint32_t value) {
    for (unsigned shift = 0; shift < 4 * kByteBits; shift += kByteBits) {
      bytes.push_back(static_cast<std::byte>((value >> shift) & kLowByte));
    }
  };
  const auto big16 = [&bytes](std::uint16_t value) {
    bytes.push_back(static_cast<std::byte>(value >> kByteBits));
    bytes.push_back(static_cast<std::byte>(value & kLowByte));
  };
  const std::size_t address = IsIpv6(id) ? kNetworkAddressBytes : kIpv4Bytes;
  little(wire.pid);
  little(wire.size);
  for (std::size_t i = 0; i < address; ++i) {
    bytes.push_back(static_cast<std::byte>(wire.daddr.at(i)));
  }
  for (std::size_t i = 0; i < address; ++i) {
    bytes.push_back(static_cast<std::byte>(wire.saddr.at(i)));
  }
  big16(wire.dport);
  big16(wire.sport);
  bytes.resize(bytes.size() + kTrailerBytes + (IsTcpSend(id) ? kTimesBytes : 0));
  return bytes;
}

}  // namespace qi::etw::test_payloads
