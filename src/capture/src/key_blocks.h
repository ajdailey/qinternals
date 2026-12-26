#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "block_names.h"
#include "container_processes.h"
#include "front_list.h"
#include "key_evidence.h"
#include "name_table.h"
#include "operation_pairs.h"
#include "qi/capture/key_block_names.h"
#include "qi/capture/raw_record.h"
#include "reorder_window.h"

namespace qi::capture::detail {

// Whether a record only tells of a key's control block.
[[nodiscard]] bool IsBlockRecord(Operation operation) noexcept;

// What the control blocks gave, for the log.
struct KeyBlockCounts {
  std::size_t rundown = 0;       // Names taken from the start's rundown.
  std::uint64_t two_blocks = 0;  // Key objects without a name: their operations had two blocks.
  std::uint64_t dropped = 0;     // Names refused, and times everything was dropped, at a bound.
  // Keys whose whole name is another than their certain block's, and stays.
  std::uint64_t differing = 0;
  std::size_t containers = 0;  // Processes marked as a Windows container's.
};

// Names key objects by their control blocks. The kernel session names each block and gives the
// block of each registry operation; OperationPairs finds the manifest session's record of the same
// operation, which has the key object. A block counts for the object from its last open or close to
// its next one. The operations still held count too, those of the last kSettle of the window aside:
// the other session's event of a newer one can still come. Not thread-safe.
class KeyBlocks {
 public:
  static constexpr std::size_t kMostObjects = 524288;

  struct Options {
    std::int64_t frequency = 1;  // Performance counts per second.
    std::int64_t window = 0;     // The merge's, in performance counts.
    bool awaits_rundown = false;
    std::size_t most_objects = kMostObjects;
    BlockNames::Limits names{};
  };

  explicit KeyBlocks(const Options& options);

  // Every record, as it arrives.
  void Arrived(Channel channel, HeldRecord& held);
  // The kernel session's record of a control block (IsBlockRecord), which the window does not hold.
  void ArrivedBlock(const RawRecord& record, std::wstring name);
  // Pairs the operations up to kSettle before `now`, and tells `containers` whose keys are a
  // container's.
  void LookAhead(std::int64_t now, ContainerProcesses& containers);
  // The same for every held operation, once no more records come.
  void LookAheadToEnd(ContainerProcesses& containers);

  // Records of `channel` up to `time` can be missing.
  void Restart(Channel channel, std::int64_t time);
  // A name given before this time can be another key's: since then every key's evidence went.
  [[nodiscard]] std::int64_t names_from() const noexcept { return names_from_; }
  // The start's rundown. `certain`: no record from before it is missing.
  void SetRundown(const KeyBlockNames& read, bool certain);

  struct Answer {
    Name name;                    // The key's, or null.
    Name given;                   // The last one answered for it. Without it as `name` it is void.
    std::uint32_t container = 0;  // The process that opened the key by a host's name for it and got
                                  // a container's; its ProcessInfo::id, or 0.
  };
  // The key of `held`'s operation, as `held` leaves the window: an open's base key.
  [[nodiscard]] Answer KeyOf(const HeldRecord& held, ContainerProcesses& containers);
  // The process whose open by a whole name a key's name rests on; 0 when no open gave the name.
  struct Opener {
    std::uint32_t id = 0;
    std::uint32_t pid = 0;
  };
  // The open `held` gave its key object the name `path`.
  void Opened(const HeldRecord& held, std::wstring_view path, const Opener& opener);
  // After the row of `held`, which leaves the window.
  void Taken(const HeldRecord& held, ContainerProcesses& containers);

  [[nodiscard]] const KeyBlockCounts& counts() const noexcept { return counts_; }
  [[nodiscard]] std::uint64_t dropped() const noexcept {
    return counts_.dropped + blocks_.refused();
  }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  // The window's part in which an operation is not paired ahead: 1 / kSettle.
  static constexpr std::int64_t kSettle = 4;

  // An object's time from one open or close to the next.
  struct Epoch {
    MergeOrder from{.time = std::numeric_limits<std::int64_t>::min()};
    KeyEvidence evidence;
    Opener opener;               // Of a host's name; its id once the open left the window.
    std::uint64_t named_by = 0;  // The block `name` is of,
    std::int64_t created = 0;    // and when the block was created.
    Name name;
    Name given;            // Answer::given.
    bool counted = false;  // In two_blocks.
  };
  // A held operation on a key object.
  struct Use {
    MergeOrder order;
    std::uint64_t object = 0;
    OperationPairs::Operation operation;
    std::uint32_t container_pid = 0;  // ContainerProcesses waits for it.
    bool open = false;
    bool paired = false;
    bool taken = false;
  };
  using Epochs = FrontList<Epoch>;  // In time order.
  struct Change {
    std::uint64_t object = 0;
    std::int64_t time = 0;
  };

  void Changed(const HeldRecord& held);
  void Pair(Use& use, ContainerProcesses& containers);
  // The epochs of `object`, one of any time when it is new.
  [[nodiscard]] Epochs& EpochsOf(std::uint64_t object);
  [[nodiscard]] Use* UseOf(const HeldRecord& held);
  [[nodiscard]] static Epoch StartingAt(const MergeOrder& order);
  // The epoch of `epochs` that `order` is in; null when it is before them all.
  [[nodiscard]] static Epoch* At(Epochs& epochs, const MergeOrder& order);
  // Gives `epoch` the name of its block, once that is certain.
  void Resolve(Epoch& epoch) const;
  // Whether nothing is known of the object's key but since when it has it.
  [[nodiscard]] static bool IsIdle(const Epochs& epochs) noexcept;
  // At a bound: drops everything known.
  void StartOver();

  std::int64_t window_;
  std::size_t most_objects_;
  OperationPairs pairs_;
  BlockNames blocks_;
  std::unordered_map<std::uint64_t, Epochs> objects_;
  std::size_t epochs_ = 0;       // The places of all objects' epochs.
  std::deque<Change> idle_;      // Objects to drop from objects_ if they stay idle.
  std::deque<Use> uses_;         // In arrival order.
  std::uint64_t first_use_ = 1;  // The number of its first one.
  std::uint64_t ahead_ = 1;      // The first one LookAhead has not seen.
  std::int64_t newest_ = std::numeric_limits<std::int64_t>::min();  // Of all records.
  std::int64_t from_ =
      std::numeric_limits<std::int64_t>::min();  // No earlier use is paired or named.
  std::int64_t names_from_ = std::numeric_limits<std::int64_t>::min();
  KeyBlockCounts counts_;
};

}  // namespace qi::capture::detail
