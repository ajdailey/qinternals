#pragma once

#include <cstdint>
#include <limits>
#include <optional>

namespace qi::capture::detail {

// What a key object's paired operations say about its control block, from one open or close at its
// address to the next. An open below a key gives the key's own block and has shown no wrong pair;
// of the other operations some have, so they count only when kAgreeing name one block, and not at
// all beside an open.
class KeyEvidence {
 public:
  static constexpr std::uint32_t kAgreeing = 2;

  struct Block {
    std::uint64_t address = 0;
    std::int64_t time = 0;  // When an operation had it.
  };

  void Add(bool open, const Block& block) noexcept {
    Side& side = open ? opens_ : others_;
    if (side.count == 0) {
      side.block = block;
    }
    side.two_blocks = side.two_blocks || side.block.address != block.address;
    ++side.count;
    last_ = last_ < block.time ? block.time : last_;
  }

  // The block, once it is certain.
  [[nodiscard]] std::optional<Block> Certain() const noexcept {
    const Side& side = Used();
    const bool enough = side.count >= (opens_.count != 0 ? 1U : kAgreeing);
    return enough && !side.two_blocks ? std::optional<Block>(side.block) : std::nullopt;
  }
  [[nodiscard]] bool TwoBlocks() const noexcept { return Used().two_blocks; }
  [[nodiscard]] bool empty() const noexcept { return opens_.count == 0 && others_.count == 0; }
  // The latest operation's time.
  [[nodiscard]] std::int64_t last() const noexcept { return last_; }

 private:
  struct Side {
    Block block;
    std::uint32_t count = 0;
    bool two_blocks = false;
  };

  [[nodiscard]] const Side& Used() const noexcept { return opens_.count != 0 ? opens_ : others_; }

  Side opens_;
  Side others_;
  std::int64_t last_ = std::numeric_limits<std::int64_t>::min();
};

}  // namespace qi::capture::detail
