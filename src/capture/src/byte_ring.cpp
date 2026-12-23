#include "qi/capture/byte_ring.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>

namespace qi::capture {

ByteRing::ByteRing(std::size_t capacity) : bytes_(capacity) {
  if (capacity == 0) {
    throw std::invalid_argument("ByteRing capacity 0");
  }
}

std::size_t ByteRing::Free() const noexcept {
  const std::uint64_t used = write_ - released_.load(std::memory_order_acquire);
  return used >= bytes_.size() ? 0 : bytes_.size() - static_cast<std::size_t>(used);
}

void ByteRing::Write(std::uint64_t position, std::span<const std::byte> bytes) {
  const std::span<std::byte> area(bytes_.all());
  const auto start = static_cast<std::size_t>(position % area.size());
  const std::size_t first = std::min(bytes.size(), area.size() - start);
  std::ranges::copy(bytes.first(first), area.subspan(start).begin());
  std::ranges::copy(bytes.subspan(first), area.begin());
}

void ByteRing::Read(std::uint64_t position, std::span<std::byte> out) const {
  const std::span<const std::byte> area(bytes_.all());
  const auto start = static_cast<std::size_t>(position % area.size());
  const std::size_t first = std::min(out.size(), area.size() - start);
  std::ranges::copy(area.subspan(start, first), out.begin());
  std::ranges::copy(area.first(out.size() - first), out.subspan(first).begin());
}

}  // namespace qi::capture
