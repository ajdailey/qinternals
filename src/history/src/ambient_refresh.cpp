#include "qi/history/ambient_refresh.h"

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/expected.h"

namespace qi::history {

struct AmbientRefresh::State {
  State(LogSink& sink, std::unique_ptr<snapshot::ProcessSnapshotter> process_snapshotter,
        std::unique_ptr<snapshot::SystemSnapshotter> system_snapshotter, HistoryConfig config)
      : log(&sink),
        processes(std::move(process_snapshotter)),
        system(std::move(system_snapshotter)),
        history(config) {}

  LogSink* log;
  std::unique_ptr<snapshot::ProcessSnapshotter> processes;
  std::unique_ptr<snapshot::SystemSnapshotter> system;
  CounterHistory history;
  // Held by the run in progress: a run of a replaced timer entry overlapping one of the new
  // entry skips, and RunNow waits, since Take runs one call at a time.
  std::timed_mutex run_mutex;

  std::mutex mutex;  // Guards the members below; held for no call.
  // The Processes tab's default columns.
  snapshot::ColumnSet columns = snapshot::ColumnSet()
                                    .With(snapshot::Column::kUser)
                                    .With(snapshot::Column::kImagePath)
                                    .With(snapshot::Column::kGuiObjects);
  Latest latest;
  std::shared_ptr<const Listener> published;
  std::optional<Error> last_failure;  // Logged at WARN once until a run succeeds.
};

namespace {

constexpr std::wstring_view kComponent = L"history";

}  // namespace

AmbientRefresh::AmbientRefresh(workers::Workers& workers, LogSink& log,
                               std::unique_ptr<snapshot::ProcessSnapshotter> processes,
                               std::unique_ptr<snapshot::SystemSnapshotter> system,
                               HistoryConfig config)
    : workers_(workers),
      state_(std::make_shared<State>(log, std::move(processes), std::move(system), config)) {
  workers_.AddShutdownStep(workers::Phase::kRelease, L"process handle cache",
                           [state = state_] { state->processes->ReleaseHandles(); });
  // qi-sid: account-name lookups, which can block past the join bound (Workers README).
  static_cast<void>(
      workers_.DedicatedAbandonable(L"sid", [state = state_](const std::stop_token& stop) {
        state->processes->RunAccountLookups(stop);
      }));
}

AmbientRefresh::~AmbientRefresh() { Stop(); }

void AmbientRefresh::Start(std::chrono::milliseconds interval) {
  Stop();
  timer_ = workers_.Every(interval, workers::Pool::kIo, L"ambient refresh",
                          [state = state_](const std::stop_token& stop) { Run(state, stop); });
}

void AmbientRefresh::Stop() {
  if (timer_.valid()) {
    timer_.Cancel();
    timer_ = workers::TimerHandle();
  }
}

void AmbientRefresh::SetColumns(snapshot::ColumnSet columns) {
  const std::scoped_lock lock(state_->mutex);
  state_->columns = columns;
}

void AmbientRefresh::SetPublished(Listener listener) {
  std::shared_ptr<const Listener> replaced =
      listener ? std::make_shared<const Listener>(std::move(listener)) : nullptr;
  const std::scoped_lock lock(state_->mutex);
  std::swap(state_->published, replaced);
}

Result<Latest> AmbientRefresh::RunNow(const std::stop_token& stop) {
  std::unique_lock running(state_->run_mutex, std::defer_lock);
  while (!running.try_lock_for(kRunNowPoll)) {
    if (stop.stop_requested()) {
      return std::unexpected(Error::Win32(snapshot::kErrorCancelled, L"refresh"));
    }
  }
  return RunLocked(state_, stop);
}

Latest AmbientRefresh::latest() const {
  const std::scoped_lock lock(state_->mutex);
  return state_->latest;
}

const CounterHistory& AmbientRefresh::history() const { return state_->history; }

void AmbientRefresh::Run(const std::shared_ptr<State>& state, const std::stop_token& stop) {
  const std::unique_lock running(state->run_mutex, std::try_to_lock);
  if (!running.owns_lock()) {
    return;
  }
  // RunLocked logs a failure; the timer has no caller to report it to.
  if (const Result<Latest> run = RunLocked(state, stop); !run) {
    return;
  }
}

Result<Latest> AmbientRefresh::RunLocked(const std::shared_ptr<State>& state,
                                         const std::stop_token& stop) {
  snapshot::ColumnSet columns;
  {
    const std::scoped_lock lock(state->mutex);
    columns = state->columns;
  }
  Result<std::shared_ptr<const snapshot::ProcessSnapshot>> processes =
      state->processes->Take(columns, stop);
  std::shared_ptr<const snapshot::SystemSnapshot> system = state->system->Take(stop);
  if (!processes) {
    if (processes.error().code() == snapshot::kErrorCancelled) {
      return std::unexpected(processes.error());
    }
    bool first = false;
    {
      const std::scoped_lock lock(state->mutex);
      first = state->last_failure != processes.error();
      state->last_failure = processes.error();
    }
    if (first && state->log->Enabled(LogLevel::kWarn)) {
      state->log->Write(LogLevel::kWarn, kComponent,
                        L"process snapshot failed: " + processes.error().ToString());
    }
    return std::unexpected(processes.error());
  }
  state->history.Append(**processes, *system);
  // The replaced pair is freed after the lock, so latest() never waits on the free.
  Latest replaced{.processes = std::move(*processes), .system = std::move(system), .ticks = 0};
  Latest published;
  std::shared_ptr<const Listener> listener;
  {
    const std::scoped_lock lock(state->mutex);
    state->last_failure.reset();
    replaced.ticks = state->latest.ticks + 1;
    std::swap(state->latest, replaced);
    published = state->latest;
    listener = state->published;
  }
  if (listener) {
    (*listener)(published);
  }
  return published;
}

}  // namespace qi::history
