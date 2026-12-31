#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "qi/capture/hash_index.h"

namespace qi::capture {

// The appender's index over the stack parts of one segment. A part is a run of a stack's addresses
// in one half, user or kernel; one with the same addresses and the same version of its half's
// modules has the same module for each address, so the same frame rows. Compares whole keys, never
// hashes alone, and hashes with HashSeed: a program chooses its return addresses. Past `most_bytes`
// it takes no more parts and still finds the ones it has. Not thread-safe.
class StackIndex {
 public:
  struct Key {
    std::uint64_t modules = 0;  // The version of the part's half (ModuleVersions).
    std::span<const std::uint64_t> addresses{};
  };

  explicit StackIndex(std::size_t most_bytes) noexcept : most_bytes_(most_bytes) {}

  // Appends the frame rows of `key` to `frames`; false, with nothing appended, for an unknown one.
  [[nodiscard]] bool Find(const Key& key, std::vector<std::uint32_t>& frames) const;
  // Adds a key Find does not know, at most kMostFrames addresses, with a frame row for each.
  void Add(const Key& key, std::span<const std::uint32_t> frames);

  // The slots a Find of `key` looks at.
  [[nodiscard]] std::size_t ProbesOf(const Key& key) const;
  [[nodiscard]] std::size_t RetainedBytes() const noexcept {
    return BytesOf(slots_.size(), blocks_.size());
  }

  static constexpr std::size_t kBlockWords = 8192;
  static constexpr std::size_t kMostFrames = 256;

 private:
  // An entry is its header, its addresses and its frame rows, two to a word, in one block.
  static constexpr std::size_t kHeaderWords = 2;  // The version and the count.
  static constexpr std::size_t kFirstSlots = 1024;
  static_assert(kHeaderWords + kMostFrames + (kMostFrames / 2) <= kBlockWords);

  struct Slot {
    std::uint32_t hash = 0;
    std::uint32_t at = 0;  // The entry's word plus one; 0: empty.
  };

  [[nodiscard]] static constexpr std::size_t BytesOf(std::size_t slots,
                                                     std::size_t blocks) noexcept {
    return (slots * sizeof(Slot)) + (blocks * kBlockWords * sizeof(std::uint64_t));
  }
  // The slots of a table with room for one more entry.
  [[nodiscard]] std::size_t SlotsForNext() const noexcept;
  [[nodiscard]] std::uint32_t HashOf(const Key& key) const noexcept;
  // The entry's words from its header on.
  [[nodiscard]] std::span<const std::uint64_t> At(const Slot& slot) const;
  // The empty slot that ends the run of `hash`.
  [[nodiscard]] Slot& EmptySlot(std::uint32_t hash);
  void Resize(std::size_t slots);

  std::size_t most_bytes_;
  std::uint64_t seed_ = HashSeed();
  std::vector<Slot> slots_;  // Open addressing; a power of two.
  std::size_t size_ = 0;
  std::vector<std::unique_ptr<std::vector<std::uint64_t>>> blocks_;
  std::size_t used_ = kBlockWords;  // Words used in the last block.
};

}  // namespace qi::capture
