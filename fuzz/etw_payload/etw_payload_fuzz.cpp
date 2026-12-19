// The payload walker and the Kernel-Network decoder over an input that describes a layout and a
// payload (etw_payload_input.h). Any input ends with every field located inside the payload or
// failed, and the decoder's answer, without a crash or a read outside the input.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "etw_payload_input.h"
#include "qi/common/expected.h"
#include "qi/etw/kernel_network.h"
#include "qi/etw/payload_reader.h"
#include "qi/native/etw_calls.h"

namespace qi::etw::fuzz {
namespace {

constexpr std::size_t kHeaderBytes = 4;
constexpr std::size_t kFieldBytes = 8;
constexpr std::size_t kMaxFields = 32;
constexpr std::uint8_t kNoIndex = 0xFF;
constexpr std::uint16_t kStructType = 0xFFFF;
constexpr unsigned kByteBits = 8;
constexpr std::size_t kFlagsAt = 2;
constexpr std::size_t kCountAt = 3;
constexpr std::size_t kLengthIndexAt = 6;  // In a field's eight bytes.
constexpr std::size_t kCountIndexAt = 7;
constexpr std::array<std::wstring_view, 6> kNames{L"PID",   L"size",  L"daddr",
                                                  L"saddr", L"dport", L"sport"};

[[nodiscard]] std::uint16_t Word(std::span<const std::byte> bytes) {
  return static_cast<std::uint16_t>(static_cast<unsigned>(bytes.front()) |
                                    (static_cast<unsigned>(bytes.back()) << kByteBits));
}

[[nodiscard]] std::byte At(std::span<const std::byte> bytes, std::size_t index) {
  return bytes.subspan(index, 1).front();
}

[[nodiscard]] std::optional<std::size_t> IndexOf(std::byte value) {
  if (static_cast<std::uint8_t>(value) == kNoIndex) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(value);
}

}  // namespace

std::optional<PayloadInput> ReadPayloadInput(std::span<const std::byte> input) {
  if (input.size() < kHeaderBytes) {
    return std::nullopt;
  }
  PayloadInput parsed;
  parsed.id = Word(input.first(2));
  parsed.pointer_size = (static_cast<unsigned>(At(input, kFlagsAt)) & 1U) != 0
                            ? sizeof(std::uint32_t)
                            : sizeof(std::uint64_t);
  const std::size_t fields = static_cast<std::size_t>(At(input, kCountAt)) % (kMaxFields + 1);
  if (input.size() < kHeaderBytes + (fields * kFieldBytes)) {
    return std::nullopt;
  }
  for (std::size_t i = 0; i < fields; ++i) {
    const std::span<const std::byte> bytes =
        input.subspan(kHeaderBytes + (i * kFieldBytes), kFieldBytes);
    native::EtwField field;
    field.name = i < kNames.size() ? std::wstring(kNames.at(i)) : std::format(L"f{}", i);
    const std::uint16_t type = Word(bytes.first(2));
    field.is_struct = type == kStructType;
    field.in_type = field.is_struct ? 0 : type;
    field.length = Word(bytes.subspan(2, 2));
    field.count = Word(bytes.subspan(4, 2));
    field.length_from = IndexOf(At(bytes, kLengthIndexAt));
    field.count_from = IndexOf(At(bytes, kCountIndexAt));
    parsed.layout.fields.push_back(std::move(field));
  }
  parsed.payload = input.subspan(kHeaderBytes + (fields * kFieldBytes));
  return parsed;
}

int EtwPayloadOneInput(const std::uint8_t* data, std::size_t size) {
  const std::optional<PayloadInput> input = ReadPayloadInput(std::as_bytes(std::span(data, size)));
  if (!input) {
    return 0;
  }
  const PayloadReader reader(input->layout, input->payload, input->pointer_size);
  for (const native::EtwField& field : input->layout.fields) {
    const Result<FieldExtent> extent = reader.Extent(field.name);
    if (extent && extent->offset + extent->size > input->payload.size()) {
      std::abort();
    }
  }
  [[maybe_unused]] const Result<std::optional<NetworkEvent>> decoded =
      KernelNetworkDecoder::Decode(input->id, input->layout, input->payload, input->pointer_size);
  return 0;
}

}  // namespace qi::etw::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls EtwPayloadOneInput.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::etw::fuzz::EtwPayloadOneInput(data, size);
}
#endif
