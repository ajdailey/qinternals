#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "front_list.h"
#include "name_table.h"
#include "qi/capture/key_block_names.h"

namespace qi::capture::detail {

// The names of the key control blocks over time, from the kernel session's create and delete events
// and the start's rundown. Windows gives a block's address to another key within seconds, so a name
// counts from its create to its delete. Not thread-safe.
class BlockNames {
 public:
  struct Limits {
    static constexpr std::size_t kBlocks = std::size_t{1} << 18;
    static constexpr std::size_t kBytes = std::size_t{64} << 20;

    std::size_t blocks = kBlocks;
    std::size_t bytes = kBytes;  // Of the names' text.
  };
  // A block's key.
  struct Life {
    Name name;  // Null when it is not known.
    std::int64_t created = kBeforeCapture;
    std::int64_t deleted = std::numeric_limits<std::int64_t>::max();
  };

  // An event of a block, or the block an operation had.
  struct BlockAt {
    std::uint64_t block = 0;
    std::int64_t time = 0;
  };

  // `slack`: how long after a block's delete the event of its key's last operation can come.
  // `awaits_rundown`: SetRundown is still to come.
  BlockNames(const Limits& limits, std::int64_t slack, bool awaits_rundown)
      : limits_(limits), slack_(slack), awaits_rundown_(awaits_rundown) {}

  // The events, as they arrive.
  void Created(const BlockAt& at, std::wstring name);
  void Deleted(const BlockAt& at);
  // Takes the names of the blocks no create event up to their time names; how many. A block had its
  // name since before the capture then.
  std::size_t SetRundown(const std::vector<KeyBlockName>& names);
  // Events up to `time` are missing: no name from before it is certain.
  void Restart(std::int64_t time);

  // The key of the block at its time; nullopt when none is known.
  [[nodiscard]] std::optional<Life> At(const BlockAt& at) const;
  // No time before `time` is asked for any more.
  void Prune(std::int64_t time);

  [[nodiscard]] std::size_t size() const noexcept { return blocks_.size(); }
  // Names refused at a limit.
  [[nodiscard]] std::uint64_t refused() const noexcept { return refused_; }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  using Lives = FrontList<Life>;  // One address's, the oldest first.

  // Adds a life in its place; false at the limit of blocks.
  bool Add(std::uint64_t block, Life life);
  void RemoveFirst(Lives& lives);

  Limits limits_;
  std::int64_t slack_;
  bool awaits_rundown_;
  std::int64_t from_ = kBeforeCapture;  // Creates before it are not counted.
  std::int64_t pruned_ = kBeforeCapture;
  std::unordered_map<std::uint64_t, Lives> blocks_;
  std::deque<BlockAt> deletes_;
  std::size_t text_bytes_ = 0;
  std::size_t places_ = 0;  // Of all blocks' lives.
  std::uint64_t refused_ = 0;
};

}  // namespace qi::capture::detail
