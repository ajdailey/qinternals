#include "record_text.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iterator>
#include <span>
#include <string>
#include <vector>

#include "qi/snapshot/endpoint_snapshot.h"

namespace qi::capture::detail {
namespace {

constexpr unsigned kByteBits = 8;
constexpr unsigned kPortBits = 16;
constexpr std::uint32_t kPortMask = 0xFFFF;

[[nodiscard]] std::wstring Endpoint(std::span<const std::byte> bytes, bool ipv6,
                                    std::uint32_t port) {
  snapshot::IpAddress address;
  address.ipv6 = ipv6;
  const std::size_t size = std::min(bytes.size(), address.bytes.size());
  std::ranges::transform(bytes.first(size), address.bytes.begin(),
                         [](std::byte byte) { return std::to_integer<std::uint8_t>(byte); });
  const std::wstring text = snapshot::AddressText(address);
  return ipv6 ? std::format(L"[{}]:{}", text, port) : std::format(L"{}:{}", text, port);
}

}  // namespace

std::wstring Utf16Text(std::span<const std::byte> bytes) {
  std::wstring text(bytes.size() / 2, L'\0');
  for (std::size_t i = 0; i < text.size(); ++i) {
    const std::span<const std::byte> unit = bytes.subspan(2 * i, 2);
    text.at(i) = static_cast<wchar_t>(std::to_integer<unsigned>(unit.front()) |
                                      (std::to_integer<unsigned>(unit.back()) << kByteBits));
  }
  return text;
}

std::wstring AnsiText(std::span<const std::byte> bytes) {
  std::wstring text;
  text.reserve(bytes.size());
  std::ranges::transform(bytes, std::back_inserter(text), [](std::byte byte) {
    return static_cast<wchar_t>(std::to_integer<unsigned char>(byte));
  });
  return text;
}

std::wstring AddressPair(const RawRecord& record, std::span<const std::byte> source,
                         std::span<const std::byte> destination) {
  const bool ipv6 = (record.flags & record_flag::kIpv6) != 0;
  return std::format(L"{} -> {}", Endpoint(source, ipv6, record.info >> kPortBits),
                     Endpoint(destination, ipv6, record.info & kPortMask));
}

void ReadStack(std::span<const std::byte> stack, std::size_t frame_bytes,
               std::vector<std::uint64_t>& addresses) {
  addresses.clear();
  if (frame_bytes != sizeof(std::uint64_t) && frame_bytes != sizeof(std::uint32_t)) {
    return;
  }
  for (; stack.size() >= frame_bytes; stack = stack.subspan(frame_bytes)) {
    std::uint64_t address = 0;  // Little-endian, as every supported Windows is.
    std::memcpy(&address, stack.data(), frame_bytes);
    addresses.push_back(address);
  }
}

}  // namespace qi::capture::detail
