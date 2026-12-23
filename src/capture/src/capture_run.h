#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>

#include "merger.h"
#include "qi/capture/capture.h"
#include "qi/workers/operation.h"

namespace qi::capture {

// The part of a stop the merge has at least: storing what the window and the channels hold.
inline constexpr std::chrono::milliseconds kMergeStopShare{2500};
// How long a stop waits past its bound for the merge's thread to see it.
inline constexpr std::chrono::milliseconds kMergeEndBound{500};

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
    native::PerformanceClock clock;
  };
  // What a turn of the merge does besides its records.
  struct Orders {
    std::optional<std::int64_t> clear_from;
    bool finish = false;
    bool drained = false;  // The consumers had: their trailing gaps are known.
    std::chrono::steady_clock::time_point deadline;
  };

  class ThreadMark;

  Shared(workers::Workers& pool, LogSink& sink, std::unique_ptr<CaptureBackend> backend,
         CaptureEnvironment env);

  [[nodiscard]] Result<void> StartThreads(const std::shared_ptr<Shared>& self,
                                          const std::shared_ptr<Run>& run);
  // The two threads' tasks.
  void Merge(Run& run, const std::stop_token& stop) noexcept;
  void MergeUntilStopped(Run& run, detail::Merger& merger, const std::stop_token& stop);
  void FlushUntilStopped(const std::stop_token& stop);

  // One turn over both channels; false when it left records in one.
  [[nodiscard]] static bool Drain(Run& run, detail::Merger& merger,
                                  std::array<std::int64_t, kChannels>& last);
  // Stores what is held, then the trailing gaps; false when `deadline` or `stop` came first.
  [[nodiscard]] static bool FinishStore(Run& run, detail::Merger& merger, const Orders& ordered,
                                        const std::stop_token& stop);
  void ReplaceStore(Run& run, detail::Merger& merger, std::int64_t from);
  void Measure(Run& run, const detail::Merger& merger);
  // The merge of run `id` ended: the phase it leaves, and why.
  void MergeEnded(std::uint64_t id, bool complete, std::wstring reason) noexcept;
  void MergeEndedLocked(bool complete, std::wstring reason) noexcept;
  void MergeFailed(std::uint64_t id) noexcept;

  // A failed start's threads: both end without storing more.
  void CancelThreads() noexcept;

  // Publishes `next` as a CaptureView. Under mutex.
  void PublishLocked();
  // Also wakes every waiter; without memory for a view, publishes `spare`. Under mutex.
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
  std::uint64_t run_id = 0;
  bool merge_running = false;
  bool merge_reported = false;  // The merge of this start told its end.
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
