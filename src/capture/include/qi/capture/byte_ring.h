#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include "qi/capture/unset_buffer.h"

namespace qi::capture {

// A bounded byte area between one producer and one consumer, beside a SpscQueue: the producer
// writes a record's parts at the write position before it pushes the record, and the consumer
// releases them, in order, once it has read the record. A position is a byte count since the
// start; the area holds the bytes between the released position and the write position. Its memory
// is allocated at construction, and first touched by the parts that reach it.
class ByteRing {
 public:
  // Throws std::invalid_argument for a capacity of 0.
  explicit ByteRing(std::size_t capacity);

  [[nodiscard]] std::size_t capacity() const noexcept { return bytes_.size(); }

  // Producer: the bytes free for writing.
  [[nodiscard]] std::size_t Free() const noexcept;
  [[nodiscard]] std::uint64_t write_position() const noexcept { return write_; }
  // Copies `bytes` to `position` (at or after the write position, inside Free); the caller
  // checks the room.
  void Write(std::uint64_t position, std::span<const std::byte> bytes);
  // Moves the write position to `end`, once the record those bytes belong to is queued.
  void Commit(std::uint64_t end) noexcept { write_ = end; }

  // Consumer: copies `out.size()` bytes from `position`.
  void Read(std::uint64_t position, std::span<std::byte> out) const;
  // Frees every byte before `end`.
  void Release(std::uint64_t end) noexcept { released_.store(end, std::memory_order_release); }

 private:
  UnsetBuffer<std::byte> bytes_;
  std::atomic<std::uint64_t> released_{0};  // The consumer writes it.
  std::uint64_t write_ = 0;                 // The producer's alone.
};

}  // namespace qi::capture
