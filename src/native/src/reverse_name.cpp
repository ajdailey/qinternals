#include "reverse_name.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>

#include "qi/native/endpoints.h"

namespace qi::native {
namespace {

constexpr std::size_t kV4Bytes = 4;
constexpr std::size_t kMappedV4Offset = 12;
constexpr std::array<std::uint8_t, kMappedV4Offset> kMappedPrefix{0, 0, 0, 0, 0,    0,
                                                                  0, 0, 0, 0, 0xFF, 0xFF};
constexpr unsigned kNibbleBits = 4;
constexpr unsigned kLowNibble = 0xF;

}  // namespace

std::wstring ReverseName(const IpEndpoint& address) {
  const std::span<const std::uint8_t> bytes(address.address);
  const bool mapped =
      address.ipv6 && std::ranges::equal(bytes.first(kMappedV4Offset), kMappedPrefix);
  if (!address.ipv6 || mapped) {
    const std::size_t offset = mapped ? kMappedV4Offset : 0;
    std::wstring name;
    for (std::size_t i = kV4Bytes; i > 0; --i) {
      name += std::format(L"{}.", address.address.at(offset + i - 1));
    }
    return name + L"in-addr.arpa";
  }
  std::wstring name;
  for (std::size_t i = kIpAddressBytes; i > 0; --i) {
    const unsigned byte = address.address.at(i - 1);
    name += std::format(L"{:x}.{:x}.", byte & kLowNibble, byte >> kNibbleBits);
  }
  return name + L"ip6.arpa";
}

}  // namespace qi::native
