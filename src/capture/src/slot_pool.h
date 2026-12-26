#pragma once

#include <cstddef>
#include <cstdint>
#include <set>
#include <utility>
#include <vector>

namespace qi::capture::detail {

// Numbered slots in blocks of kBlock. A slot comes from the lowest block with room, so there are
// never more blocks than the most slots in use at once need, and after a burst the high blocks
// empty and are freed while the pool stays in use; kSpareBlocks empty ones are kept. Not
// thread-safe.
template <typename T>
class SlotPool {
 public:
  static constexpr std::size_t kBlock = 1024;
  static constexpr std::size_t kSpareBlocks = 32;

  // A slot holding T{}, valid until its Release.
  [[nodiscard]] std::uint32_t Acquire() {
    if (with_room_.empty()) {
      AddBlock();
    }
    const std::uint32_t index = *with_room_.begin();
    Block& block = blocks_.at(index);
    empty_ -= block.free.size() == kBlock ? 1U : 0U;
    const std::uint32_t slot = block.free.back();
    block.free.pop_back();
    if (block.free.empty()) {
      with_room_.erase(with_room_.begin());
    }
    return (index * kBlockSlots) + slot;
  }

  void Release(std::uint32_t slot) {
    const std::uint32_t index = slot / kBlockSlots;
    Block& block = blocks_.at(index);
    block.items.at(slot % kBlockSlots) = T{};
    if (block.free.empty()) {
      with_room_.insert(index);
    }
    block.free.push_back(slot % kBlockSlots);
    if (block.free.size() == kBlock && ++empty_ > kSpareBlocks) {
      without_storage_.push_back(index);
      with_room_.erase(index);
      block = Block{};
      --empty_;
    }
  }

  [[nodiscard]] T& At(std::uint32_t slot) {
    return blocks_.at(slot / kBlockSlots).items.at(slot % kBlockSlots);
  }
  [[nodiscard]] const T& At(std::uint32_t slot) const {
    return blocks_.at(slot / kBlockSlots).items.at(slot % kBlockSlots);
  }

  // The blocks with storage.
  [[nodiscard]] std::size_t blocks() const noexcept {
    return blocks_.size() - without_storage_.size();
  }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept {
    return (blocks() * kBlock * (sizeof(T) + sizeof(std::uint32_t))) +
           (blocks_.capacity() * sizeof(Block));
  }

 private:
  static constexpr auto kBlockSlots = static_cast<std::uint32_t>(kBlock);

  struct Block {
    std::vector<T> items;             // kBlock of them, or none.
    std::vector<std::uint32_t> free;  // The slots not in use.
  };

  void AddBlock() {
    Block added{.items = std::vector<T>(kBlock), .free = {}};
    added.free.reserve(kBlock);
    for (std::uint32_t slot = kBlockSlots; slot != 0; --slot) {
      added.free.push_back(slot - 1);
    }
    if (without_storage_.empty()) {
      blocks_.emplace_back();
      without_storage_.push_back(static_cast<std::uint32_t>(blocks_.size() - 1));
    }
    const std::uint32_t index = without_storage_.back();
    with_room_.insert(index);
    without_storage_.pop_back();
    blocks_.at(index) = std::move(added);
    ++empty_;
  }

  std::vector<Block> blocks_;
  std::set<std::uint32_t> with_room_;           // Blocks with storage and a free slot.
  std::vector<std::uint32_t> without_storage_;  // Blocks that were freed.
  std::size_t empty_ = 0;                       // Blocks with storage and no slot in use.
};

}  // namespace qi::capture::detail
