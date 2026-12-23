#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "qi/capture/event.h"

namespace qi::capture {

// A fixed buffer of rows, written once: StoredEvents from the front, their stacks (32-bit
// FrameRow indexes) from the back. One thread appends; any thread reads the first published()
// rows, without a lock: a row's bytes are never written again once published.
class EventChunk {
 public:
  explicit EventChunk(std::size_t bytes) : bytes_(bytes), back_(bytes) {}

  // Appender: whether a row with `frames` frames fits.
  [[nodiscard]] bool Fits(std::size_t frames) const noexcept;
  // Appender: stores the row, which Fits, with its stack, and publishes it.
  void Append(StoredEvent event, std::span<const std::uint32_t> frames);

  [[nodiscard]] std::uint32_t published() const noexcept {
    return published_.load(std::memory_order_acquire);
  }
  // Row `index`, below published().
  [[nodiscard]] StoredEvent At(std::uint32_t index) const;
  // Sets `to` to the frames of a row of this chunk.
  void FramesOf(const StoredEvent& event, std::vector<std::uint32_t>& to) const;
  [[nodiscard]] std::size_t bytes() const noexcept { return bytes_.size(); }

 private:
  std::vector<std::byte> bytes_;
  std::size_t back_;  // The appender's: where the stacks begin.
  std::atomic<std::uint32_t> published_{0};
};

}  // namespace qi::capture
