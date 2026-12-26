#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <type_traits>

#include "qi/capture/unset_buffer.h"

namespace qi::capture {

// A bounded queue between one producer thread and one consumer thread, without a lock: TryPush
// never waits, so a full queue is the producer's to count. The memory of every element is allocated
// at construction, and first touched by the push that reaches it. Positions are 64-bit counts that
// never wrap in practice.
template <typename T>
class SpscQueue {
  static_assert(std::is_trivially_copyable_v<T>);

 public:
  // Throws std::invalid_argument for a capacity of 0.
  explicit SpscQueue(std::size_t capacity) : slots_(Checked(capacity)) {}
  SpscQueue(const SpscQueue&) = delete;
  SpscQueue& operator=(const SpscQueue&) = delete;
  SpscQueue(SpscQueue&&) = delete;
  SpscQueue& operator=(SpscQueue&&) = delete;
  ~SpscQueue() = default;

  // Producer: false when the queue holds `capacity` elements.
  [[nodiscard]] bool TryPush(const T& value) {
    const std::uint64_t tail = tail_.load(std::memory_order_relaxed);
    if (tail - producer_head_ >= slots_.size()) {
      producer_head_ = head_.load(std::memory_order_acquire);
      if (tail - producer_head_ >= slots_.size()) {
        return false;
      }
    }
    At(tail) = std::bit_cast<Slot>(value);
    tail_.store(tail + 1, std::memory_order_release);
    return true;
  }

  // Consumer: the oldest element; nullopt when the queue is empty.
  [[nodiscard]] std::optional<T> TryPop() {
    const std::uint64_t head = head_.load(std::memory_order_relaxed);
    if (head == consumer_tail_) {
      consumer_tail_ = tail_.load(std::memory_order_acquire);
      if (head == consumer_tail_) {
        return std::nullopt;
      }
    }
    const T value = std::bit_cast<T>(At(head));
    head_.store(head + 1, std::memory_order_release);
    return value;
  }

  [[nodiscard]] std::size_t capacity() const noexcept { return slots_.size(); }
  // Elements queued at some moment during the call. Any thread.
  [[nodiscard]] std::size_t SizeApprox() const noexcept {
    const std::uint64_t head = head_.load(std::memory_order_acquire);
    const std::uint64_t tail = tail_.load(std::memory_order_acquire);
    return tail >= head ? static_cast<std::size_t>(tail - head) : 0;
  }

 private:
  static constexpr std::size_t kPadBytes = 64;

  // An element's bytes: unlike a T, which can have member initializers, it is left as allocated.
  struct alignas(T) Slot {
    std::array<std::byte, sizeof(T)> bytes;
  };

  [[nodiscard]] static std::size_t Checked(std::size_t capacity) {
    if (capacity == 0) {
      throw std::invalid_argument("SpscQueue capacity 0");
    }
    return capacity;
  }

  [[nodiscard]] Slot& At(std::uint64_t position) noexcept {
    return slots_.all().subspan(static_cast<std::size_t>(position % slots_.size()), 1).front();
  }

  UnsetBuffer<Slot> slots_;
  std::atomic<std::uint64_t> head_{0};      // The next to pop; the consumer writes it.
  std::uint64_t consumer_tail_ = 0;         // The consumer's last read of tail_.
  std::array<std::byte, kPadBytes> pad_{};  // Keeps the two sides on separate cache lines.
  std::atomic<std::uint64_t> tail_{0};      // The next to push; the producer writes it.
  std::uint64_t producer_head_ = 0;         // The producer's last read of head_.
};

}  // namespace qi::capture
