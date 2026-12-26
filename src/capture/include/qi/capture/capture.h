#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>

#include "qi/capture/capture_sessions.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/event_segment.h"
#include "qi/capture/event_store.h"
#include "qi/capture/known_process.h"
#include "qi/capture/losses.h"
#include "qi/capture/merge_counters.h"
#include "qi/common/expected.h"
#include "qi/native/performance_clock.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class ProcessReads;
class Workers;
}  // namespace qi::workers

namespace qi::capture {

inline constexpr std::chrono::milliseconds kFlushPeriod{250};
inline constexpr std::chrono::milliseconds kViewPeriod{100};

enum class CapturePhase : std::uint8_t {
  kStopped,
  kStarting,
  kRunning,
  kEnded,     // A session ended by itself; the rows it delivered are stored. Stop leaves it.
  kFailed,    // The merge failed and the sessions were stopped. Stop or Start leaves it.
  kStopping,  // Stop drains the consumers, then the merge.
};

// A capture at one moment. Immutable. It holds its store: after a start or a clear, the last one to
// let go of an older view frees up to the store's limit, so drop such a view on a worker.
struct CaptureView {
  CapturePhase phase = CapturePhase::kStopped;
  // Advanced by each start and each clear: a new store.
  std::uint64_t generation = 0;
  std::shared_ptr<const EventStore> store;  // Null before the first start.
  bool clearing = false;                    // A Clear is still to replace `store`.
  std::uint64_t events = 0;                 // Rows stored since the start or the last clear,
  std::uint64_t discarded = 0;              // and those the ring released.
  std::uint64_t dropped = 0;  // Records the channels had no room for, since the start.
  LossCounts losses{};        // Every reason, read once a second and at the stop.
  MergeCounters merge{};
  StoreBytes retained{};
  MergeBytes merge_bytes{};  // The capture's memory outside the store.
  // How far the last row stored is behind the clock while records are held; the reorder window at
  // least.
  std::chrono::milliseconds lag{0};
  FilterRows filter{};
  std::size_t open_names_given_up = 0;  // OpenObjects::given_up of the start.
  native::PerformanceClock clock{};     // The start, for the rows' times.
  // Why the phase is kEnded or kFailed, or what the last stop left out: the first of them.
  std::wstring reason{};
  // Whether the recording ended by itself, kEnded or kFailed, also once a stop has made it
  // kStopped.
  bool ended = false;
  // Whether the last stop stored every record delivered; true before one.
  bool complete = true;
};

// What the capture asks the system besides its sessions.
struct CaptureEnvironment {
  std::function<native::PerformanceClock()> clock;
  std::function<std::int64_t()> now;  // Performance counter.
  // The whole command line of a running process, for one the kernel's record cut; nullopt when it
  // cannot be read. Called on the I/O pool: a process can hold the read up, which must have a
  // deadline (workers::BoundedProcessReads).
  std::function<std::optional<RunningCommandLine>(std::uint32_t pid)> read_command_line;
  // The time by which a stop and the merge it ends keep to the stop's bound.
  std::function<std::chrono::steady_clock::time_point()> stop_clock =
      std::chrono::steady_clock::now;
  // Runs on the starting thread once the capture's threads run, before the start tells its result.
  // Set by tests only.
  std::function<void()> after_threads_start{};
};
// Command lines are read through `reads`.
[[nodiscard]] CaptureEnvironment SystemCaptureEnvironment(
    std::shared_ptr<workers::ProcessReads> reads);

// The activity capture: both sessions (CaptureSessions), the merge of their channels into an
// EventStore on qi-capture-merge, and qi-capture-flush, which hands the sessions' partly filled
// buffers over every kFlushPeriod. The merge publishes a CaptureView every kViewPeriod. A merge
// that fails (out of memory) stops the sessions and leaves kFailed with its reason. A store that a
// start or a clear replaced is freed on the I/O pool, not by the caller or the merge. Thread-safe.
class Capture {
 public:
  Capture(workers::Workers& workers, LogSink& log, std::unique_ptr<CaptureBackend> backend,
          CaptureEnvironment environment);
  Capture(const Capture&) = delete;
  Capture& operator=(const Capture&) = delete;
  Capture(Capture&&) = delete;
  Capture& operator=(Capture&&) = delete;
  // Ends both threads and stops the sessions without draining. Blocks up to 2 s: destroy it on a
  // worker, or after Workers' shutdown, and not during a Start or Stop.
  ~Capture();

  // Starts a capture into a new store. Fails with ERROR_INVALID_STATE unless stopped or failed and
  // the last run's threads end within 1 s, with ERROR_CANCELLED when `stop` or a Stop comes during
  // it, or as CaptureSessions::Start, or when the merge fails meanwhile, with ERROR_OUTOFMEMORY or
  // ERROR_INTERNAL_ERROR and its reason; it is then stopped. Blocks (the open files and keys):
  // call it from a worker.
  [[nodiscard]] Result<void> Start(const CaptureOptions& options, const StoreLimits& limits,
                                   const std::stop_token& stop);
  // ERROR_ELEVATION_REQUIRED when Start would fail with it. Changes nothing.
  [[nodiscard]] Result<void> CheckElevated() const;
  // Stops the sessions, then stores what they delivered, within CaptureOptions::stop_bound; true
  // when every record delivered is stored. Otherwise view()->reason says what is missing. During a
  // start it cancels the start; during another Stop it waits for that one's result. Blocks: call it
  // from a worker.
  [[nodiscard]] bool Stop();
  // Replaces the store with an empty one, at the merge's next turn when it runs: view()->clearing
  // until then or until the capture is stopped, and its generation then advances. Rows of events
  // before the call are left out.
  void Clear();

  [[nodiscard]] CapturePhase phase() const noexcept;
  // Never null. Any thread, without waiting for the capture's.
  [[nodiscard]] std::shared_ptr<const CaptureView> view() const;

 private:
  struct Shared;

  std::shared_ptr<Shared> shared_;
};

}  // namespace qi::capture
