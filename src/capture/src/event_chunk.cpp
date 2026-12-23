#include "qi/capture/event_chunk.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace qi::capture {

bool EventChunk::Fits(std::size_t frames) const noexcept {
  const std::size_t rows = std::size_t{published_.load(std::memory_order_relaxed)} + 1;
  return (rows * sizeof(StoredEvent)) + (frames * sizeof(std::uint32_t)) <= back_;
}

void EventChunk::Append(StoredEvent event, std::span<const std::uint32_t> frames) {
  const std::uint32_t index = published_.load(std::memory_order_relaxed);
  const std::span<std::byte> bytes(bytes_);
  if (!frames.empty()) {
    back_ -= frames.size_bytes();
    std::memcpy(bytes.subspan(back_).data(), frames.data(), frames.size_bytes());
  }
  event.frame_offset = static_cast<std::uint32_t>(back_);
  event.frames = static_cast<std::uint16_t>(frames.size());
  std::memcpy(bytes.subspan(index * sizeof(StoredEvent)).data(), &event, sizeof(StoredEvent));
  published_.store(index + 1, std::memory_order_release);
}

StoredEvent EventChunk::At(std::uint32_t index) const {
  StoredEvent event;
  std::memcpy(&event,
              std::span(bytes_).subspan(index * sizeof(StoredEvent), sizeof(StoredEvent)).data(),
              sizeof(StoredEvent));
  return event;
}

std::vector<std::uint32_t> EventChunk::FramesOf(const StoredEvent& event) const {
  std::vector<std::uint32_t> frames(event.frames);
  if (!frames.empty()) {
    const std::size_t size = std::span(frames).size_bytes();
    std::memcpy(frames.data(), std::span(bytes_).subspan(event.frame_offset, size).data(), size);
  }
  return frames;
}

}  // namespace qi::capture
