#include "qi/capture/hash_index.h"

#include <cstdint>
#include <random>

namespace qi::capture {

std::uint64_t HashSeed() {
  static const std::uint64_t kSeed = [] {
    constexpr unsigned kHalf = 32;
    std::random_device random;
    const std::uint64_t high = random();
    return (high << kHalf) | random();
  }();
  return kSeed;
}

}  // namespace qi::capture
