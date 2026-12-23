// The synthetic records of qi_capture_bench.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "qi/capture/raw_record.h"

namespace qi::capture::bench {

inline constexpr std::int64_t kFrequency = 10'000'000;  // Of the records' times.

// Of every 100 records, 24 are file operations and their completions and 5 registry operations. As
// the sink leaves them, each operation has a stack of 35 frames, the mean measured, and a
// completion none: one stack of 16,384, over the modules of the process and the kernel's. The
// others are the kernel session's initiations and filter callbacks. Its records view its buffers.
class Records {
 public:
  Records();

  // Image load `number` of Images(), each in the manifest channel, to come before the others.
  [[nodiscard]] Draft Image(std::uint64_t number) const;
  [[nodiscard]] static std::uint64_t Images() noexcept;

  [[nodiscard]] Draft Make(std::uint64_t number) const;
  // Whether record `number` comes through the manifest channel.
  [[nodiscard]] static bool IsManifest(std::uint64_t number) noexcept;

 private:
  static constexpr std::size_t kFrames = 35;

  void AddStack(Draft& draft, std::uint64_t number) const;

  std::vector<std::vector<std::byte>> paths_;
  std::vector<std::array<std::uint64_t, kFrames>> stacks_;
};

}  // namespace qi::capture::bench
