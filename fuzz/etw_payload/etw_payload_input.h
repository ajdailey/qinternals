#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "qi/native/etw_calls.h"

namespace qi::etw::fuzz {

// One etw_payload input, as etw_payload_fuzz.cpp reads it.
struct PayloadInput {
  std::uint16_t id = 0;
  std::size_t pointer_size = sizeof(std::uint64_t);
  native::EtwLayout layout;
  std::span<const std::byte> payload;
};

// Reads an input: the event id (2 bytes, little-endian), a flags byte (bit 0: 4-byte pointers),
// the field count (1 byte, at most kMaxFields), then per field the in-type, the length and the
// count (2 bytes each; in-type 0xFFFF is a struct) and the indexes its length and count come from
// (1 byte each, 0xFF for none); the rest is the payload. The first six fields are named PID, size,
// daddr, saddr, dport and sport, the decoder's names; later ones f6, f7 and so on. nullopt for an
// input too short for its header.
[[nodiscard]] std::optional<PayloadInput> ReadPayloadInput(std::span<const std::byte> input);

}  // namespace qi::etw::fuzz
