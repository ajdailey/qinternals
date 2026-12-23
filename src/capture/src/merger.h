#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "event_names.h"
#include "process_tracker.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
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
  // The whole command line of a running process, for one the kernel's record cut; nullopt when it
  // cannot be read. Called on the merge thread.
  std::function<std::optional<std::wstring>(std::uint32_t pid)> read_command_line{};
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
  // Stores the rows of every record whose window has passed at `now`.
  void Advance(std::int64_t now);
  // Stores the first `count` held records whatever their time; whether any is left. For the end of
  // a capture, once both channels are empty.
  [[nodiscard]] bool Flush(std::size_t count);
  // The marker of a gap no record followed, after every row.
  void TrailingGap(Channel channel, std::uint64_t dropped);

  // The time of the last record stored; the lowest value before the first.
  [[nodiscard]] std::int64_t last_time() const noexcept { return last_time_; }
  [[nodiscard]] MergeCounters Counters() const noexcept;

 private:
  void ProcessFirst();
  void Join(HeldRecord& held, std::uint32_t slot);

  void OnFile(HeldRecord& held, std::uint32_t slot);
  void OnFileCreate(const HeldRecord& held, StoredEvent row);
  void OnRegistry(const HeldRecord& held);
  void OnProcessStart(HeldRecord& held, std::uint32_t slot);
  void OnKernelProcessStart(const HeldRecord& held);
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
  ProcessTracker processes_;
  std::int64_t last_time_ = std::numeric_limits<std::int64_t>::min();
  std::int64_t gap_ = kBeforeCapture;  // The latest gap in either channel.
  MergeCounters counters_;

  // One pass of an operation through the attached filters, by thread.
  struct FilterPass {
    std::uint32_t tid = 0;
    std::uint64_t irp = 0;
    std::uint64_t object = 0;
    std::uint64_t first_routine = 0;
    std::uint32_t major = 0;
  };
  std::vector<FilterPass> filter_passes_;

  std::vector<std::uint64_t> addresses_;
  std::vector<DraftFrame> frames_;
};

}  // namespace qi::capture::detail
