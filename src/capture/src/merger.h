#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "command_line_reads.h"
#include "container_processes.h"
#include "event_names.h"
#include "filter_passes.h"
#include "key_blocks.h"
#include "open_key_names.h"
#include "process_tracker.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/capture/key_block_names.h"
#include "qi/capture/known_process.h"
#include "qi/capture/merge_counters.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "reorder_window.h"

namespace qi::capture::detail {

struct MergeOptions {
  static constexpr std::int64_t kWindowMs = 2000;
  static constexpr std::size_t kMaxHeld = std::size_t{1} << 20;
  static constexpr std::size_t kMaxHeldBytes = std::size_t{256} << 20;
  static constexpr std::size_t kMaxFilterThreads = 4096;

  std::int64_t frequency = 1;  // Query performance counts per second.
  // How long a record is held for the ones before it: the measured delivery lag of a real-time
  // session (p99 1.44 s at a 250 ms flush) and a margin.
  std::int64_t window_ms = kWindowMs;
  std::size_t max_held = kMaxHeld;             // Records in the window,
  std::size_t max_held_bytes = kMaxHeldBytes;  // and their parts' bytes.
  std::size_t max_filter_threads = kMaxFilterThreads;
  NameLimits names{};
  TrackerLimits processes{};
  // Reads the whole command line of a running process, for one the kernel's record cut. Null: none
  // is read. Outlives the merger.
  CommandLineReads* command_lines = nullptr;
  // Advance stores nothing until SetOpenKeys' names are settled.
  bool await_open_keys = false;
  // Its registry records until that read's end have no row.
  CaptureThread capture_thread{};
};

// What one Merger::Advance stores at most.
struct MostRows {
  std::size_t count = std::numeric_limits<std::size_t>::max();
};

// Joins both channels' records into the store's rows in time order: each operation with its
// completion, path, process and stack modules. One thread uses it.
class Merger {
 public:
  Merger(const MergeOptions& options, const OpenObjects& open,
         std::span<const KnownProcess> running, EventStore& store);

  // Rows go to `store` from here on, but for those of records before `from`.
  void SetStore(EventStore& store, std::int64_t from) noexcept {
    store_ = &store;
    first_time_ = from;
  }

  void Add(Channel channel, const RawRecord& record, const PartReader& parts);
  // Stores the rows of the records whose window has passed at `now`, at most `most` records;
  // whether more are due.
  bool Advance(std::int64_t now, MostRows most = {});
  void SetOpenKeys(OpenKeys keys) { open_keys_.Set(std::move(keys)); }
  // The start's control blocks, before SetOpenKeys.
  void SetKeyBlocks(KeyBlockNames names) { block_names_ = std::move(names); }
  // Records of `channel` up to `now` can be missing without a marker so far.
  void MissingUpTo(Channel channel, std::int64_t now) { key_blocks_.Restart(channel, now); }
  // The sessions counted a loss by `now` that has no marker: a key's name from before it can be
  // another key's.
  void LostUpTo(std::int64_t now) {
    MissingUpTo(Channel::kKernel, now);
    MissingUpTo(Channel::kManifest, now);
    keys_lost_ = std::max(keys_lost_, now);
  }
  [[nodiscard]] KeyBlockCounts key_block_counts() const noexcept;
  [[nodiscard]] bool AwaitsOpenKeys() const noexcept { return open_keys_.awaited(); }
  // Whether every record from before the read of the open keys can be here at `now`.
  [[nodiscard]] bool OpenKeysDue(std::int64_t now) const noexcept {
    return open_keys_.Due(now, window_);
  }
  // Whether the wait for that has to end. `stopping`: since when a stop drains.
  [[nodiscard]] bool OpenKeysOverdue(std::int64_t now,
                                     std::optional<std::int64_t> stopping) const noexcept {
    return open_keys_.Overdue(now, window_, stopping);
  }
  // Takes over the names of the open keys and ends the wait for them. `missing`, a static text,
  // tells why a record from before their read can be missing without a marker: the names are
  // dropped then.
  void SettleOpenKeys(std::wstring_view missing) {
    settled_ = open_keys_.Settle(missing, held_, names_);
    key_blocks_.SetRundown(std::exchange(block_names_, {}), missing.empty());
  }
  // What the wait's end gave, once.
  [[nodiscard]] std::optional<SettledKeys> TakeSettledKeys() noexcept {
    return std::exchange(settled_, std::nullopt);
  }
  // Gives the held records that have a cut command line the whole ones read since the last call. A
  // record stored before its answer keeps the cut one.
  void TakeCommandLines();
  // Stores the first `count` held records whatever their time; whether any is left. For the end of
  // a capture, once both channels are empty.
  [[nodiscard]] bool Flush(std::size_t count);
  // The marker of a gap no record followed, after every row.
  void TrailingGap(Channel channel, std::uint64_t dropped);

  // The time of the last record stored; the lowest value before the first.
  [[nodiscard]] std::int64_t last_time() const noexcept { return last_time_; }
  [[nodiscard]] MergeCounters Counters() const noexcept;
  // The merge's own parts.
  [[nodiscard]] MergeBytes RetainedBytes() const noexcept;

 private:
  void ProcessFirst();
  void Join(HeldRecord& held, std::uint32_t slot);

  void OnFile(HeldRecord& held, std::uint32_t slot);
  void OnFileCreate(const HeldRecord& held, StoredEvent row);
  void OnRegistry(const HeldRecord& held);
  // The key of a registry operation: the name of the key object `object`, or its control block's.
  [[nodiscard]] EventNames::Found KeyName(const HeldRecord& held, std::uint64_t object);
  void OnProcessStart(HeldRecord& held, std::uint32_t slot);
  void OnKernelProcessStart(const HeldRecord& held);
  // The command line of a kernel start record, whole when it was read from the process that
  // `create_time` tells.
  [[nodiscard]] CommandLine CommandLineOf(const HeldRecord& held, std::uint64_t create_time) const;
  void OnProcess(const HeldRecord& held);
  void OnNetwork(const HeldRecord& held);
  void OnMap(const HeldRecord& held);
  void OnFilter(const HeldRecord& held);
  // A path record that came before its operation: joined to it.
  void OnPath(HeldRecord& held, std::uint32_t slot);
  void OnName(const HeldRecord& held);

  // The operation's completion and path, from the records after it in its chain.
  void JoinFile(HeldRecord& held, std::uint32_t slot, StoredEvent& row);
  [[nodiscard]] StoredEvent RowOf(const HeldRecord& held, EventKind kind) const;
  // Adds the row of `held`, issued by `process`, with `found` as the path.
  void Store(const HeldRecord& held, StoredEvent row, const ProcessInstance& process,
             std::wstring_view path, std::wstring_view detail = {});
  void StoreNamed(const HeldRecord& held, StoredEvent row, const EventNames::Found& found,
                  std::wstring_view detail = {});
  void StoreMarker(Channel channel, std::int64_t time, std::uint64_t dropped);

  MergeOptions options_;
  std::int64_t window_;
  EventStore* store_;
  std::int64_t first_time_ = std::numeric_limits<std::int64_t>::min();
  ReorderWindow held_;
  EventNames names_;
  OpenKeyNames open_keys_;
  std::optional<SettledKeys> settled_;
  ProcessTracker processes_;
  ContainerProcesses containers_;
  KeyBlocks key_blocks_;
  KeyBlockNames block_names_;  // Until they are settled.
  std::int64_t last_time_ = std::numeric_limits<std::int64_t>::min();
  std::int64_t gap_ = kBeforeCapture;        // The latest gap in either channel.
  std::int64_t keys_lost_ = kBeforeCapture;  // LostUpTo's latest.
  std::uint64_t keys_differing_ = 0;         // KeyBlockCounts::differing.
  MergeCounters counters_;
  FilterPasses filter_passes_;
  // The held records whose command line is asked for, by slot, with the read's ticket: its lower
  // half is the slot, its upper one the read's number, since a slot is used again.
  std::unordered_map<std::uint32_t, std::uint64_t> asked_;
  std::uint32_t reads_asked_ = 0;
  std::vector<std::uint64_t> addresses_;
};

}  // namespace qi::capture::detail
