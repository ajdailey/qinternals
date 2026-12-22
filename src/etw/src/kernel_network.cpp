#include "qi/etw/kernel_network.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/etw/payload_reader.h"
#include "qi/etw/schema_cache.h"
#include "qi/etw/session.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

constexpr std::uint32_t kErrorInvalidData = 13;  // ERROR_INVALID_DATA
constexpr std::size_t kIpv4Bytes = 4;
constexpr std::size_t kAddressStart = 8;  // After PID and size.
constexpr unsigned kByteBits = 8;

struct DataEvent {
  std::uint16_t id;
  NetworkProtocol protocol;
  NetworkDirection direction;
  bool ipv6;
};

constexpr std::size_t kDataEventCount = 8;
constexpr std::array<DataEvent, kDataEventCount> kDataEvents{{
    {.id = 10,
     .protocol = NetworkProtocol::kTcp,
     .direction = NetworkDirection::kSend,
     .ipv6 = false},
    {.id = 11,
     .protocol = NetworkProtocol::kTcp,
     .direction = NetworkDirection::kReceive,
     .ipv6 = false},
    {.id = 26,
     .protocol = NetworkProtocol::kTcp,
     .direction = NetworkDirection::kSend,
     .ipv6 = true},
    {.id = 27,
     .protocol = NetworkProtocol::kTcp,
     .direction = NetworkDirection::kReceive,
     .ipv6 = true},
    {.id = 42,
     .protocol = NetworkProtocol::kUdp,
     .direction = NetworkDirection::kSend,
     .ipv6 = false},
    {.id = 43,
     .protocol = NetworkProtocol::kUdp,
     .direction = NetworkDirection::kReceive,
     .ipv6 = false},
    {.id = 58,
     .protocol = NetworkProtocol::kUdp,
     .direction = NetworkDirection::kSend,
     .ipv6 = true},
    {.id = 59,
     .protocol = NetworkProtocol::kUdp,
     .direction = NetworkDirection::kReceive,
     .ipv6 = true},
}};

// A field the decoder reads, where the fixed layout puts it.
struct FixedField {
  std::wstring_view name;
  FieldExtent extent;
};

constexpr std::size_t kFixedFieldCount = 6;

[[nodiscard]] std::array<FixedField, kFixedFieldCount> FixedFields(std::size_t address) {
  const std::size_t ports = kAddressStart + (2 * address);
  return {{{.name = L"PID", .extent = {.offset = 0, .size = sizeof(std::uint32_t)}},
           {.name = L"size",
            .extent = {.offset = sizeof(std::uint32_t), .size = sizeof(std::uint32_t)}},
           {.name = L"daddr", .extent = {.offset = kAddressStart, .size = address}},
           {.name = L"saddr", .extent = {.offset = kAddressStart + address, .size = address}},
           {.name = L"dport", .extent = {.offset = ports, .size = sizeof(std::uint16_t)}},
           {.name = L"sport",
            .extent = {.offset = ports + sizeof(std::uint16_t), .size = sizeof(std::uint16_t)}}}};
}

[[nodiscard]] std::uint16_t NetworkOrder(std::span<const std::byte> bytes) {
  return static_cast<std::uint16_t>((static_cast<unsigned>(bytes.front()) << kByteBits) |
                                    static_cast<unsigned>(bytes.back()));
}

[[nodiscard]] std::array<std::uint8_t, kNetworkAddressBytes> AddressOf(
    std::span<const std::byte> bytes) {
  std::array<std::uint8_t, kNetworkAddressBytes> address{};
  std::ranges::transform(bytes, address.begin(),
                         [](std::byte byte) { return static_cast<std::uint8_t>(byte); });
  return address;
}

}  // namespace

SessionSpec KernelNetworkSession() {
  return {.kind = L"network",
          .mode = native::EtwLoggerMode::kRealTime,
          .providers = {{.id = kKernelNetworkProvider,
                         .level = kTraceLevelVerbose,
                         .keywords = kKernelNetworkKeywords,
                         .stacks = false,
                         .rundown_keywords = 0}},
          .classic_flags = 0,
          .buffer_kib = 0,
          .minimum_buffers = 0,
          .maximum_buffers = 0,
          .flush_timer = std::chrono::seconds{0},
          .stacks = false};
}

Result<std::optional<NetworkEvent>> KernelNetworkDecoder::Decode(const native::EtwEvent& event) {
  if (event.provider != kKernelNetworkProvider ||
      std::ranges::find(kDataEvents, event.id, &DataEvent::id) == kDataEvents.end()) {
    return std::nullopt;
  }
  const Result<std::shared_ptr<const native::EtwLayout>> layout = schemas_->Find(event);
  if (!layout) {
    return std::unexpected(layout.error());
  }
  return Decode(event.id, **layout, event.payload, event.pointer_size);
}

Result<std::optional<NetworkEvent>> KernelNetworkDecoder::Decode(std::uint16_t id,
                                                                 const native::EtwLayout& layout,
                                                                 std::span<const std::byte> payload,
                                                                 std::size_t pointer_size) {
  const auto kind = std::ranges::find(kDataEvents, id, &DataEvent::id);
  if (kind == kDataEvents.end()) {
    return std::nullopt;
  }
  const PayloadReader reader(layout, payload, pointer_size);
  const std::size_t address = kind->ipv6 ? kNetworkAddressBytes : kIpv4Bytes;
  for (const FixedField& fixed : FixedFields(address)) {
    const Result<FieldExtent> extent = reader.Extent(fixed.name);
    if (!extent) {
      return std::unexpected(extent.error());
    }
    if (*extent != fixed.extent) {
      return std::unexpected(Error::Win32(
          kErrorInvalidData,
          std::format(L"Kernel-Network event {}: {} at offset {}, {} bytes; expected offset {}, {} "
                      L"bytes",
                      id, fixed.name, extent->offset, extent->size, fixed.extent.offset,
                      fixed.extent.size)));
    }
  }
  const auto bytes = [&reader](std::wstring_view name) { return *reader.Bytes(name); };
  NetworkEvent decoded;
  decoded.protocol = kind->protocol;
  decoded.direction = kind->direction;
  decoded.ipv6 = kind->ipv6;
  decoded.pid = *reader.UInt32(L"PID");
  decoded.size = *reader.UInt32(L"size");
  const bool own_end_is_source =
      kind->protocol == NetworkProtocol::kTcp || kind->direction == NetworkDirection::kSend;
  const std::wstring_view local_address = own_end_is_source ? L"saddr" : L"daddr";
  const std::wstring_view local_port = own_end_is_source ? L"sport" : L"dport";
  const std::wstring_view remote_address = own_end_is_source ? L"daddr" : L"saddr";
  const std::wstring_view remote_port = own_end_is_source ? L"dport" : L"sport";
  decoded.local_address = AddressOf(bytes(local_address));
  decoded.local_port = NetworkOrder(bytes(local_port));
  decoded.remote_address = AddressOf(bytes(remote_address));
  decoded.remote_port = NetworkOrder(bytes(remote_port));
  return decoded;
}

}  // namespace qi::etw
