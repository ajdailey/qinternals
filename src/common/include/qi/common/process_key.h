#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace qi {

// Identifies one process instance. Windows reuses a PID after the process exits; the create
// time distinguishes the reuse. Orders by PID, then create time.
struct ProcessKey {
  std::uint32_t pid = 0;
  // Process create time in 100 ns intervals since 1601-01-01 UTC (FILETIME).
  std::uint64_t create_time = 0;

  friend auto operator<=>(const ProcessKey&, const ProcessKey&) = default;
};

}  // namespace qi

template <>
struct std::hash<qi::ProcessKey> {
  [[nodiscard]] std::size_t operator()(const qi::ProcessKey& key) const noexcept {
    // The hash_combine mixing step: the 64-bit golden-ratio constant and two shifts.
    constexpr std::size_t kGoldenRatio = 0x9E3779B97F4A7C15;
    constexpr int kLeftShift = 6;
    std::size_t seed = std::hash<std::uint64_t>{}(key.create_time);
    seed ^= std::hash<std::uint32_t>{}(key.pid) + kGoldenRatio + (seed << kLeftShift) + (seed >> 2);
    return seed;
  }
};
