#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "qi/capture/raw_record.h"
#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"

namespace qi::etw::fuzz {

// The decoder an input is for: its provider or event class.
enum class PayloadSource : std::uint8_t {
  kNetwork,         // Microsoft-Windows-Kernel-Network.
  kFile,            // Microsoft-Windows-Kernel-File.
  kRegistry,        // Microsoft-Windows-Kernel-Registry.
  kProcess,         // Microsoft-Windows-Kernel-Process.
  kKernelFile,      // FileIo; the id's low byte is the opcode.
  kKernelRegistry,  // Registry; the id's low byte is the opcode.
  kKernelProcess,   // Process; the id's low byte is the opcode.
  kKernelImage,     // Image; the id's low byte is the opcode.
  kDisk,  // Microsoft-Windows-Kernel-Disk: set by the flags' bit 5, whatever bits 1-3 are.
};
inline constexpr std::size_t kPayloadSourceCount = 8;  // Those that bits 1-3 name.

// One etw_payload input, as etw_payload_fuzz.cpp reads it.
struct PayloadInput {
  std::uint16_t id = 0;
  std::uint8_t version = 0;  // Read for kDisk alone; 0 otherwise.
  std::size_t pointer_size = sizeof(std::uint64_t);
  PayloadSource source = PayloadSource::kNetwork;
  bool no_schema = false;  // The schema lookup fails: the classic fixed layouts decode.
  native::EtwLayout layout;
  std::span<const std::byte> payload;
};

// Reads an input: the event id (2 bytes, little-endian), a flags byte (bit 0: 4-byte pointers;
// bits 1-3: the PayloadSource, taken modulo kPayloadSourceCount; bit 4: no schema; bit 5: kDisk,
// and then bits 6-7: the event version), the field count (1 byte, at most kMaxFields), then per
// field the in-type, the length and the count (2 bytes each; in-type 0xFFFF is a struct) and the
// indexes its length and count come from (1 byte each, 0xFF for none); the rest is the payload.
// Fields take the names the source's decoder reads, in the order FieldNames lists them; later ones
// are f<index>. nullopt for an input too short for its header.
[[nodiscard]] std::optional<PayloadInput> ReadPayloadInput(std::span<const std::byte> input);

// The field names of `source`'s inputs, by position.
[[nodiscard]] std::span<const std::wstring_view> FieldNames(PayloadSource source);

// The event an input describes, as the consumer callback sees it: a classic source's opcode is
// the id's low byte, under event id 0.
[[nodiscard]] native::EtwEvent EventOf(const PayloadInput& input);

// The draft the source's decoder makes of the input, through the input's layout, or with the
// schema lookup failing under no_schema.
[[nodiscard]] Result<std::optional<capture::Draft>> DecodeInput(const PayloadInput& input);

}  // namespace qi::etw::fuzz
