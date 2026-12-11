#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

namespace qi::native::layouts {

// The process a layout describes: a native 64-bit process (x64 or ARM64), or a WOW64 process
// read through its 32-bit structures.
enum class ProcessWidth : std::uint8_t { k64, kWow64 };

// The size of a pointer in a process of `width`. UNICODE_STRING.Buffer sits at this offset,
// after the two 16-bit lengths.
[[nodiscard]] constexpr std::size_t PointerSize(ProcessWidth width) noexcept {
  return width == ProcessWidth::kWow64 ? sizeof(std::uint32_t) : sizeof(std::uint64_t);
}

// The `last` of the newest row of a table: it covers every later build. A row is checked against
// documented values on every build not in its verified list (layout_check.h, wow64_check.h).
inline constexpr std::uint32_t kOpenEnded = 0xFFFFFFFFU;

// Windows build numbers, first to last inclusive.
struct BuildRange {
  std::uint32_t first = 0;
  std::uint32_t last = 0;

  [[nodiscard]] constexpr bool Contains(std::uint32_t build) const noexcept {
    return build >= first && build <= last;
  }
};

// The offsets of one structure for a build range and process width, with the builds the
// offsets were verified on, per host architecture. An empty list means unverified; the row is
// still used.
template <typename Offsets>
struct LayoutRow {
  BuildRange builds;
  ProcessWidth width = ProcessWidth::k64;
  Offsets offsets;
  std::span<const std::uint32_t> verified_x64;
  std::span<const std::uint32_t> verified_arm64;
};

// Whether `build` is missing from `row`'s verified list for this executable's architecture.
template <typename Offsets>
[[nodiscard]] constexpr bool Unverified(const LayoutRow<Offsets>& row,
                                        std::uint32_t build) noexcept {
#if defined(_M_ARM64)
  const std::span<const std::uint32_t> verified = row.verified_arm64;
#else
  const std::span<const std::uint32_t> verified = row.verified_x64;
#endif
  return std::ranges::find(verified, build) == verified.end();
}

// The row covering `build` for `width`, or null when no row does: the features that read the
// structure are then unavailable on that build. A table's rows for one width do not overlap.
template <typename Offsets>
[[nodiscard]] constexpr const LayoutRow<Offsets>* FindRow(std::span<const LayoutRow<Offsets>> rows,
                                                          std::uint32_t build,
                                                          ProcessWidth width) noexcept {
  for (const LayoutRow<Offsets>& row : rows) {
    if (row.width == width && row.builds.Contains(build)) {
      return &row;
    }
  }
  return nullptr;
}

}  // namespace qi::native::layouts
