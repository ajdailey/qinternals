#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace qi::capture::detail {

// Slot numbers for a bounded table, ordered by their last use. A freed slot is given out again
// first, so the numbers stay below the most ever in use. Not thread-safe.
class LruSlots {
 public:
  static constexpr std::uint32_t kNone = ~std::uint32_t{0};

  // A slot, used now: at most one past those given out before.
  [[nodiscard]] std::uint32_t Acquire();
  void Touch(std::uint32_t slot);
  void Release(std::uint32_t slot);
  // The slot unused longest; kNone when none is in use.
  [[nodiscard]] std::uint32_t oldest() const noexcept { return last_; }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept {
    return links_.capacity() * sizeof(Link);
  }

 private:
  struct Link {
    std::uint32_t previous = kNone;
    std::uint32_t next = kNone;  // Also chains the free slots.
  };

  void Unlink(std::uint32_t slot);
  void LinkFirst(std::uint32_t slot);

  std::vector<Link> links_;
  std::uint32_t first_ = kNone;
  std::uint32_t last_ = kNone;
  std::uint32_t free_ = kNone;
};

}  // namespace qi::capture::detail
