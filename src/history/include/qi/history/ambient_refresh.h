#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <stop_token>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/history/counter_history.h"
#include "qi/history/published.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/process_snapshotter.h"
#include "qi/snapshot/system_snapshotter.h"
#include "qi/workers/workers.h"

namespace qi::history {

inline constexpr std::chrono::milliseconds kDefaultInterval{1000};
inline constexpr std::chrono::milliseconds kRunNowPoll{10};

using Listener = std::function<void(const Latest&)>;

// The ambient tier: a Workers::Every task on the I/O pool that takes the process and system
// snapshots at the update interval, appends them to the CounterHistory and publishes them. One run
// at a time: a run that finds another in progress (a restart's old and new timer entries) skips.
// The constructor starts the `qi-sid` thread (Workers::DedicatedAbandonable), which looks up the
// account names the process snapshot queues, so a slow domain controller never delays a run, and
// registers a Phase::kRelease shutdown step that closes the process handle cache.
//
// Each successful run calls the published listener (SetPublished) on the run's thread with the new
// pair. RunNow runs one run on the calling worker, after a run in progress.
//
// Every task holds the shared state, not this object: a task the timer queued before the
// destructor's Cancel still runs safely after it, and `qi-sid` can outlive Workers.
class AmbientRefresh {
 public:
  AmbientRefresh(workers::Workers& workers, LogSink& log,
                 std::unique_ptr<snapshot::ProcessSnapshotter> processes,
                 std::unique_ptr<snapshot::SystemSnapshotter> system, HistoryConfig config = {});
  AmbientRefresh(const AmbientRefresh&) = delete;
  AmbientRefresh& operator=(const AmbientRefresh&) = delete;
  AmbientRefresh(AmbientRefresh&&) = delete;
  AmbientRefresh& operator=(AmbientRefresh&&) = delete;
  // Stops the timer.
  ~AmbientRefresh();

  // Starts the timer at `interval`, or restarts it at a new one.
  void Start(std::chrono::milliseconds interval = kDefaultInterval);
  void Stop();
  // The per-process columns the next runs request.
  void SetColumns(snapshot::ColumnSet columns);
  // Called after each successful run, on the run's worker thread, outside every lock of this
  // class; it must not block. An empty function removes the listener. A run in progress can
  // still call the listener it read before the change.
  void SetPublished(Listener listener);
  // One run on the calling thread, a worker: waits for a run in progress, polling `stop` every
  // kRunNowPoll, then runs and publishes. Fails with ERROR_CANCELLED when `stop` is requested
  // first, or with the process snapshot's error (logged as a timer run's).
  [[nodiscard]] Result<Latest> RunNow(const std::stop_token& stop);

  [[nodiscard]] Latest latest() const;
  [[nodiscard]] const CounterHistory& history() const;

 private:
  struct State;

  // A timer run: skips while another run holds the run lock.
  static void Run(const std::shared_ptr<State>& state, const std::stop_token& stop);
  // One run under the run lock: both snapshots, the history append, the published pair, the
  // listener.
  static Result<Latest> RunLocked(const std::shared_ptr<State>& state, const std::stop_token& stop);

  workers::Workers& workers_;
  std::shared_ptr<State> state_;
  workers::TimerHandle timer_;
};

}  // namespace qi::history
