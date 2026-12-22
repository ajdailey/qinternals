// FileIo map and name events of a rundown, for the rundown tests.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "qi/etw/classic_events.h"
#include "qi/native/etw_calls.h"

namespace qi::etw::test {

inline constexpr std::uint64_t kNamedKey = 0xA030;
inline constexpr std::uint64_t kNamelessKey = 0xA040;
inline constexpr std::uint64_t kLowBase = 0x7FFE0000;
inline constexpr std::uint64_t kHighBase = 0x7FFF0000;
inline constexpr std::uint64_t kOtherBase = 0x1000;
inline constexpr std::uint64_t kViewSize = 0x10000;
inline constexpr std::size_t kCharBytes = 2;
inline constexpr unsigned kByteBits = 8;
inline constexpr std::uint64_t kLowByte = 0xFF;

// `value` as `Size` little-endian bytes.
template <std::size_t Size>
void Append(std::vector<std::byte>& bytes, std::uint64_t value) {
  for (std::size_t i = 0; i < Size; ++i) {
    bytes.push_back(static_cast<std::byte>((value >> (kByteBits * i)) & kLowByte));
  }
}

struct View {
  std::uint64_t base;
  std::uint64_t key;
};

// A view of System (PID 4).
[[nodiscard]] inline std::vector<std::byte> MapPayload(const View& view) {
  std::vector<std::byte> bytes;
  for (const std::uint64_t value :
       {view.base, view.key, std::uint64_t{0}, kViewSize, std::uint64_t{0}}) {
    Append<sizeof(std::uint64_t)>(bytes, value);
  }
  Append<sizeof(std::uint32_t)>(bytes, 4);
  return bytes;
}

[[nodiscard]] inline std::vector<std::byte> NamePayload(std::uint64_t key, std::wstring_view name) {
  std::vector<std::byte> bytes;
  Append<sizeof(std::uint64_t)>(bytes, key);
  for (const wchar_t c : name) {
    Append<kCharBytes>(bytes, static_cast<std::uint16_t>(c));
  }
  Append<kCharBytes>(bytes, 0);
  return bytes;
}

[[nodiscard]] inline native::EtwEvent FileIo(std::uint8_t opcode,
                                             const std::vector<std::byte>& payload) {
  native::EtwEvent event;
  event.provider = kFileIoClass;
  event.opcode = opcode;
  event.payload = payload;
  return event;
}

}  // namespace qi::etw::test
