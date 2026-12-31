#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "command_line_reads.h"
#include "merge_pump.h"
#include "merger.h"
#include "qi/capture/capture.h"
#include "qi/workers/operation.h"

namespace qi::capture {

// The part of a stop the merge has at least: storing what the window and the channels hold, and its
// thread's end.
inline constexpr std::chrono::milliseconds kMergeStopShare{2500};
// The last part of a stop's bound, in which the merge stores no more and its thread ends: this
// long, or a tenth of a shorter bound.
inline constexpr std::chrono::milliseconds kMergeEndShare{500};
// Why no open key is named, for the log.
inline constexpr std::wstring_view kEventsLost = L"events were lost or could not be decoded";

// What the capture's callers share with its two threads. `mutex` guards the members under it, for
// their reads and writes only: never across a session call, a store call or a wait.
struct Capture::Shared {
  // One start's merge. The merge thread's own, but for `store`'s readers.
  struct Run {
    std::uint64_t id = 0;
    std::shared_ptr<RecordChannel> manifest;
    std::shared_ptr<RecordChannel> kernel;
    std::shared_ptr<const OpenObjects> open;
    std::shared_ptr<EventStore> store;
    std::shared_ptr<detail::CommandLineReads> command_lines;
    native::PerformanceClock clock;
    CaptureThread starter;
    std::size_t open_bytes = 0;  // The open objects' memory, which the sessions hold until
                                 // the merge ends.
    std::optional<std::int64_t> stopping{};  // When the merge saw that a stop drains.
  };
  // What a turn of the merge does besides its records.
  struct Orders {
    std::optional<std::int64_t> clear_from;
    std::optional<OpenKeys> open_keys;  // The start's read, for the merger,
    KeyBlockNames key_blocks;           // with its rundown.
    bool finish = false;
    bool drained = false;  // The consumers had: their trailing gaps are known.
    std::chrono::steady_clock::time_point deadline;
  };

  class ThreadMark;
  // Hands the stores in `replaced` to the I/O pool at the end of its scope: declare it before the
  // lock, so that none is freed under it.
  class ReplacedRelease {
   public:
    explicit ReplacedRelease(Shared& shared) noexcept : shared_(&shared) {}
    ReplacedRelease(const ReplacedRelease&) = delete;
    ReplacedRelease& operator=(const ReplacedRelease&) = delete;
    ReplacedRelease(ReplacedRelease&&) = delete;
    ReplacedRelease& operator=(ReplacedRelease&&) = delete;
    ~ReplacedRelease() { shared_->ReleaseReplaced(); }

   private:
    Shared* shared_;
  };

  Shared(workers::Workers& pool, LogSink& sink, std::unique_ptr<CaptureBackend> backend,
         CaptureEnvironment env);

  [[nodiscard]] Result<void> StartThreads(const std::shared_ptr<Shared>& self,
                                          const std::shared_ptr<Run>& run);
  // Reads the control blocks' names and the open keys, which the running merge waits for, and
  // orders it to take them.
  // ERROR_CANCELLED when `stop` came, but success when the merge's failure requested it: Start has
  // the merge's error.
  [[nodiscard]] Result<void> HandOverOpenKeys(const std::stop_token& stop);
  // The two threads' tasks.
  void Merge(Run& run, const std::stop_token& stop) noexcept;
  void MergeUntilStopped(Run& run, detail::Merger& merger, const std::stop_token& stop);
  void FlushUntilStopped(const std::stop_token& stop);

  // After `turn`, settles the names of the open keys that are due, once the losses can be polled,
  // or drops them when the wait has to end. Also while a stop drains.
  void SettleKeys(Run& run, detail::Merger& merger, const detail::MergePump::Turn& turn);
  // Logs, once, how many names of the open keys the merge has, or why none.
  void LogOpenKeys(detail::Merger& merger) const;
  // Logs what the control blocks gave, once, at the merge's end.
  void LogKeyBlocks(const detail::Merger& merger) const;
  // A run's command line reads, on the I/O pool; null without a CaptureEnvironment::
  // read_command_line.
  [[nodiscard]] std::shared_ptr<detail::CommandLineReads> CommandLines() const;
  // Gives the merge the command lines asked for before the stop, waiting a moment for the last.
  void AwaitCommandLines(const Run& run, detail::Merger& merger, const Orders& ordered,
                         const std::stop_token& stop) const;
  // Stores what is held, then the trailing gaps; false when `deadline` or `stop` came first.
  [[nodiscard]] bool FinishStore(Run& run, detail::Merger& merger, const Orders& ordered,
                                 const std::stop_token& stop) const;
  void ReplaceStore(Run& run, detail::Merger& merger, std::int64_t from);
  // The next view's store; the last one goes to `replaced`. Under mutex.
  void SetStoreLocked(std::shared_ptr<const EventStore> store);
  // Publishes an empty store in place of the stopped capture's. Under mutex.
  void ClearLocked();
  // Does a Clear the merge has not done and takes no more; false when there was none. Under mutex.
  bool EndClearLocked();
  void ReleaseReplaced() noexcept;
  void Measure(Run& run, const detail::Merger& merger);
  // The merge of run `id` ended: the phase it leaves, and why.
  void MergeEnded(std::uint64_t id, bool complete, std::wstring reason) noexcept;
  void MergeEndedLocked(bool complete, std::wstring reason) noexcept;
  void MergeFailed(std::uint64_t id) noexcept;

  // A failed start's threads: both end without storing more.
  void CancelThreads() noexcept;

  // Publishes `next` as a CaptureView; the store of the last one goes to `replaced` when it is
  // another. Under mutex.
  void PublishLocked();
  // Also wakes every waiter, and at kStopped does a pending Clear; without memory for a view,
  // publishes `spare`. Under mutex.
  void SetPhaseLocked(CapturePhase to) noexcept;

  workers::Workers* workers;
  LogSink* log;
  CaptureEnvironment environment;
  std::unique_ptr<CaptureSessions> sessions;
  std::atomic<CapturePhase> phase{CapturePhase::kStopped};
  std::atomic<std::shared_ptr<const CaptureView>> view;

  std::mutex mutex;
  std::condition_variable_any changed;
  CaptureView next;  // What PublishLocked copies, with `phase`.
  // Stores no view has from here on. Each can be as large as the store's limit.
  std::vector<std::shared_ptr<const EventStore>> replaced;
  std::uint64_t run_id = 0;
  bool merge_running = false;
  bool merge_reported = false;    // The merge of this start told its end.
  std::uint32_t merge_error = 0;  // Why it failed, a Win32 code; 0 when it did not.
  bool flush_running = false;
  std::stop_source start_stop;
  Orders orders;
  std::chrono::milliseconds stop_bound{kDefaultStopBound};
  std::optional<workers::OperationHandle> merge_task;
  std::optional<workers::OperationHandle> flush_task;
  // Published when memory for a view cannot be had.
  std::shared_ptr<CaptureView> spare;
};

}  // namespace qi::capture
