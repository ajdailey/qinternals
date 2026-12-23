#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "qi/capture/raw_record.h"

namespace qi::capture::detail {

// UTF-16LE bytes as text; an odd last byte is left out.
[[nodiscard]] std::wstring Utf16Text(std::span<const std::byte> bytes);
// Bytes as text, one character each: a classic event's image name.
[[nodiscard]] std::wstring AnsiText(std::span<const std::byte> bytes);
// "<source address>:<port> -> <destination address>:<port>" of a Kernel-Network record, IPv6
// addresses in brackets.
[[nodiscard]] std::wstring AddressPair(const RawRecord& record, std::span<const std::byte> source,
                                       std::span<const std::byte> destination);
// The return addresses of a stack part into `addresses`.
void ReadStack(std::span<const std::byte> stack, std::size_t frame_bytes,
               std::vector<std::uint64_t>& addresses);

}  // namespace qi::capture::detail
