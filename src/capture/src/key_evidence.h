#pragma once

#include <cstdint>
#include <limits>
#include <optional>

namespace qi::capture::detail {

// What a key object's paired operations say about its control block, from one open or close at its
// address to the next. An open below a key gives the key's own block and has shown no wrong pair;
// of the other operations some have, so they count only when kAgreeing name one block, and not at
// all beside an open. Answers for operations close together rest on the same events
// (OperationPairs::Answer::several), so two of them agree only when their events are apart, and one
// for an open does not decide alone.
class KeyEvidence {
 public:
  static constexpr std::uint32_t kAgreeing = 2;

  struct Block {
    std::uint64_t address = 0;
    std::int64_t time = 0;  // When an operation had it.
  };

  // `span`: how far from the operation the events of a shared answer lie; 0 for one of its own.
  void Add(bool open, const Block& block, std::int64_t span = 0) noexcept {
    Side& side = open && span == 0 ? opens_ : others_;
    if (side.count == 0) {
      side.block = block;
    }
    side.two_blocks = side.two_blocks || side.block.address != block.address;
    if (span == 0 || shared_until_ < block.time - span) {
      ++side.count;
      shared_until_ = span == 0 ? shared_until_ : block.time + span;
    }
    last_ = last_ < block.time + span ? block.time + span : last_;
  }

  // The block, once it is certain.
  [[nodiscard]] std::optional<Block> Certain() const noexcept {
    const Side& side = Used();
    const bool enough = side.count >= (opens_.count != 0 ? 1U : kAgreeing);
    return enough && !side.two_blocks ? std::optional<Block>(side.block) : std::nullopt;
  }
  [[nodiscard]] bool TwoBlocks() const noexcept { return Used().two_blocks; }
  [[nodiscard]] bool empty() const noexcept { return opens_.count == 0 && others_.count == 0; }
  // The latest time an operation's answer rests on.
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
  std::int64_t shared_until_ = std::numeric_limits<std::int64_t>::min();  // Of those counted.
  std::int64_t last_ = std::numeric_limits<std::int64_t>::min();
};

}  // namespace qi::capture::detail
