#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace qi::capture {

// Mixes a 64-bit key, so addresses that share their low bits spread over the slots.
[[nodiscard]] constexpr std::uint64_t MixBits(std::uint64_t value) noexcept {
  // The finalizer of splitmix64 (public domain).
  constexpr std::uint64_t kFirst = 0xBF58476D1CE4E5B9;
  constexpr std::uint64_t kSecond = 0x94D049BB133111EB;
  constexpr unsigned kShift1 = 30;
  constexpr unsigned kShift2 = 27;
  constexpr unsigned kShift3 = 31;
  value = (value ^ (value >> kShift1)) * kFirst;
  value = (value ^ (value >> kShift2)) * kSecond;
  return value ^ (value >> kShift3);
}

// A random value, the same for as long as the process runs: whoever chooses keys, as the writer of
// a capture file does, cannot tell which of them share a slot.
[[nodiscard]] std::uint64_t HashSeed();

struct HashAddress {
  [[nodiscard]] std::uint64_t operator()(std::uint64_t key, std::uint64_t seed) const noexcept {
    return MixBits(key ^ seed);
  }
};

// A map from Key to a 32-bit value by open addressing in one buffer, so its bytes are known. The
// buffer grows and shrinks with the entries. Hash mixes a key with HashSeed. kNone is not a value.
// Not thread-safe.
template <typename Key, typename Hash = HashAddress>
class HashIndex {
  static_assert(std::is_trivially_copyable_v<Key>);

 public:
  static constexpr std::uint32_t kNone = ~std::uint32_t{0};

  struct Slot {
    Key key{};
    std::uint32_t value = kNone;
  };

  [[nodiscard]] std::optional<std::uint32_t> Find(const Key& key) const {
    if (slots_.empty()) {
      return std::nullopt;
    }
    const std::uint32_t value = slots_.at(Probe(key)).value;
    return value != kNone ? std::optional<std::uint32_t>(value) : std::nullopt;
  }

  // The bytes of an index with room for `entries`.
  [[nodiscard]] static constexpr std::size_t BytesFor(std::size_t entries) noexcept {
    return SlotsFor(entries) * sizeof(Slot);
  }
  // Room for `entries` without growing, for an empty index.
  void Reserve(std::size_t entries) {
    if (entries != 0) {
      Resize(SlotsFor(entries));
    }
  }

  // Adds the key, or replaces its value.
  void Set(const Key& key, std::uint32_t value) {
    if ((size_ + 1) * 4 > slots_.size() * 3) {
      Resize(slots_.empty() ? kFirstSlots : slots_.size() * 2);
    }
    Slot& slot = slots_.at(Probe(key));
    size_ += slot.value == kNone ? 1U : 0U;
    slot = Slot{.key = key, .value = value};
  }

  void Erase(const Key& key) {
    if (slots_.empty()) {
      return;
    }
    std::size_t hole = Probe(key);
    if (slots_.at(hole).value == kNone) {
      return;
    }
    --size_;
    // Moves back each later entry of the run that the hole would cut off from its first slot.
    const std::size_t mask = slots_.size() - 1;
    for (std::size_t next = (hole + 1) & mask; slots_.at(next).value != kNone;
         next = (next + 1) & mask) {
      const std::size_t home = Home(slots_.at(next).key);
      if (((next - home) & mask) >= ((next - hole) & mask)) {
        slots_.at(hole) = slots_.at(next);
        hole = next;
      }
    }
    slots_.at(hole) = Slot{};
    if (slots_.size() > kFirstSlots && size_ * kSparse < slots_.size()) {
      Resize(slots_.size() / 2);
    }
  }

  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] std::size_t capacity() const noexcept { return slots_.size(); }
  // The slots a Find of `key` looks at.
  [[nodiscard]] std::size_t ProbesOf(const Key& key) const {
    return slots_.empty() ? 0 : ((Probe(key) - Home(key)) & (slots_.size() - 1)) + 1;
  }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept { return slots_.size() * sizeof(Slot); }

 private:
  static constexpr std::size_t kFirstSlots = 64;
  // Under one entry in this many slots, half of them are given back.
  static constexpr std::size_t kSparse = 8;

  [[nodiscard]] static constexpr std::size_t SlotsFor(std::size_t entries) noexcept {
    std::size_t slots = kFirstSlots;
    while ((entries + 1) * 4 > slots * 3) {
      slots *= 2;
    }
    return slots;
  }
  [[nodiscard]] std::size_t Home(const Key& key) const {
    return static_cast<std::size_t>(Hash{}(key, seed_)) & (slots_.size() - 1);
  }
  // The slot holding `key`, or the empty one that ends its run.
  [[nodiscard]] std::size_t Probe(const Key& key) const {
    std::size_t at = Home(key);
    while (slots_.at(at).value != kNone && !(slots_.at(at).key == key)) {
      at = (at + 1) & (slots_.size() - 1);
    }
    return at;
  }
  // `slots`: a power of two above the entries.
  void Resize(std::size_t slots) {
    const std::vector<Slot> old = std::exchange(slots_, std::vector<Slot>(slots));
    for (const Slot& slot : old) {
      if (slot.value != kNone) {
        slots_.at(Probe(slot.key)) = slot;
      }
    }
  }

  std::uint64_t seed_ = HashSeed();
  std::vector<Slot> slots_;  // A power of two.
  std::size_t size_ = 0;
};

}  // namespace qi::capture
