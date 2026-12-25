#include "qi/capture/capture.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>

#include "capture_run.h"
#include "qi/capture/losses.h"
#include "qi/common/error.h"
#include "qi/common/log_sink.h"
#include "qi/native/system_info.h"
#include "qi/native/threads.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::uint32_t kErrorInvalidState = 5023;
constexpr std::chrono::seconds kThreadEndBound{1};
constexpr std::chrono::milliseconds kSessionStopFloor{100};
constexpr int kEndPart = 10;

using std::chrono::steady_clock;

// Of a start whose merge failed with `merge_error`, or that the program's end cut (0), for
// `reason`.
[[nodiscard]] Error StartCut(std::uint32_t merge_error, const std::wstring& reason) {
  return Error::Win32(merge_error != 0 ? merge_error : kErrorCancelled,
                      reason.empty() ? L"start of the capture" : reason);
}

}  // namespace

Capture::Shared::Shared(workers::Workers& pool, LogSink& sink,
                        std::unique_ptr<CaptureBackend> backend, CaptureEnvironment env)
    : workers(&pool),
      log(&sink),
      environment(std::move(env)),
      sessions(std::make_unique<CaptureSessions>(pool, sink, std::move(backend))),
      view(std::make_shared<const CaptureView>()) {}

Capture::Capture(workers::Workers& workers, LogSink& log, std::unique_ptr<CaptureBackend> backend,
                 CaptureEnvironment environment)
    : shared_(std::make_shared<Shared>(workers, log, std::move(backend), std::move(environment))) {}

Capture::~Capture() {
  Shared& shared = *shared_;
  try {
    std::unique_lock lock(shared.mutex);
    shared.start_stop.request_stop();
    for (const std::optional<workers::OperationHandle>& task :
         {shared.merge_task, shared.flush_task}) {
      if (task) {
        task->Cancel();
      }
    }
    const bool ended = shared.changed.wait_for(lock, kThreadEndBound, [&shared] {
      return !shared.merge_running && !shared.flush_running;
    });
    lock.unlock();
    if (ended) {
      shared.sessions.reset();  // Else the last thread to end stops them.
    }
  } catch (...) {
    shared.log->Write(LogLevel::kError, L"capture", L"the wait for the capture's threads failed");
  }
}

CapturePhase Capture::phase() const noexcept { return shared_->phase.load(); }

std::shared_ptr<const CaptureView> Capture::view() const { return shared_->view.load(); }

Result<void> Capture::Start(const CaptureOptions& options, const StoreLimits& limits,
                            const std::stop_token& stop) {
  Shared& shared = *shared_;
  const auto run = std::make_shared<Shared::Run>();
  run->store = std::make_shared<EventStore>(limits);
  std::stop_source start_stop;
  {
    const auto startable = [&shared] {
      const CapturePhase phase = shared.phase.load();
      return phase == CapturePhase::kStopped || phase == CapturePhase::kFailed;
    };
    const auto threads_ended = [&shared] { return !shared.merge_running && !shared.flush_running; };
    const Shared::ReplacedRelease release(shared);
    std::unique_lock lock(shared.mutex);
    // The last run's threads can outlast its stop by a moment.
    const bool ended =
        startable() && shared.changed.wait_for(lock, stop, kThreadEndBound, threads_ended);
    if (!ended || !startable()) {
      return std::unexpected(Error::Win32(kErrorInvalidState, L"start of a running capture"));
    }
    shared.spare = std::make_shared<CaptureView>();
    shared.start_stop = start_stop;
    shared.stop_bound = options.stop_bound;
    shared.merge_error = 0;
    run->id = ++shared.run_id;
    run->clock = shared.environment.clock();
    shared.next = CaptureView{
        .generation = shared.next.generation + 1, .store = run->store, .clock = run->clock};
    shared.SetPhaseLocked(CapturePhase::kStarting);
  }
  Result<void> started;
  std::size_t names_given_up = 0;
  try {
    const std::stop_callback forward(stop, [&start_stop] { start_stop.request_stop(); });
    CaptureOptions with = options;
    with.stop_bound = std::max(kSessionStopFloor, options.stop_bound - kMergeStopShare);
    started = shared.sessions->Start(with, start_stop.get_token());
    if (started && start_stop.stop_requested()) {
      started = std::unexpected(Error::Win32(kErrorCancelled, L"start of the capture"));
    }
    if (started) {
      run->manifest = shared.sessions->manifest_channel();
      run->kernel = shared.sessions->kernel_channel();
      run->open = shared.sessions->open_objects();
      run->starter = {.pid = native::CurrentProcessId(), .tid = native::CurrentThreadId()};
      names_given_up = run->open->given_up;
      started = shared.StartThreads(shared_, run);
      if (started && shared.environment.after_threads_start) {
        shared.environment.after_threads_start();
      }
      if (started) {
        started = shared.HandOverOpenKeys(start_stop.get_token());
      }
    }
  } catch (...) {
    shared.CancelThreads();
    static_cast<void>(shared.sessions->Stop());
    shared.sessions->ReleaseRecords();
    const std::scoped_lock lock(shared.mutex);
    shared.SetPhaseLocked(CapturePhase::kStopped);
    throw;
  }
  if (started) {
    const std::scoped_lock lock(shared.mutex);
    const CapturePhase phase = shared.phase.load();
    if (phase == CapturePhase::kStarting) {
      shared.next.filter = shared.sessions->filter_rows();
      shared.next.open_names_given_up = names_given_up;
      shared.SetPhaseLocked(CapturePhase::kRunning);
      return {};
    }
    // The merge failed, or the program closes: that end set the phase and the reason.
    if (phase == CapturePhase::kStopping) {
      return std::unexpected(
          StartCut(shared.merge_error, shared.next.reason));  // A Stop found it first and ends it.
    }
    shared.SetPhaseLocked(CapturePhase::kStopping);  // A Stop from here on waits for kStopped.
  }
  shared.CancelThreads();
  static_cast<void>(shared.sessions->Stop());
  shared.sessions->ReleaseRecords();
  const std::scoped_lock lock(shared.mutex);
  if (started) {
    shared.SetPhaseLocked(CapturePhase::kStopped);
    return std::unexpected(StartCut(shared.merge_error, shared.next.reason));
  }
  shared.next.reason = started.error().ToString();
  shared.SetPhaseLocked(CapturePhase::kStopped);
  return started;
}

Result<void> Capture::Shared::HandOverOpenKeys(const std::stop_token& stop) {
  OpenKeys keys = sessions->ReadOpenKeys(stop);
  const bool stopped = stop.stop_requested();
  if (!stopped && keys.end == 0) {  // The read threw.
    keys.end = environment.now();
  }
  const std::scoped_lock lock(mutex);
  if (stopped && merge_error == 0) {
    return std::unexpected(Error::Win32(kErrorCancelled, L"start of the capture"));
  }
  orders.open_keys = std::move(keys);
  changed.notify_all();
  return {};
}

void Capture::Shared::SettleKeys(Run& run, detail::Merger& merger,
                                 const detail::MergePump::Turn& turn) {
  if (!run.stopping && phase.load() == CapturePhase::kStopping) {
    run.stopping = turn.now;
  }
  if (turn.keys_due) {
    // The last poll can be older than the read.
    if (const std::optional<LossCounts> losses = sessions->TryPollLosses()) {
      merger.SettleOpenKeys(LostWithoutMarker(*losses) ? kEventsLost : std::wstring_view());
      return;
    }
  }
  // By the clock: with a backlog the time of the records taken stands far behind it.
  if (!merger.OpenKeysOverdue(turn.now, run.stopping)) {
    return;
  }
  if (turn.keys_due) {
    merger.SettleOpenKeys(L"the losses could not be read in time");
  } else if (!merger.OpenKeysOverdue(turn.now, std::nullopt)) {
    merger.SettleOpenKeys(L"the stop still waited for events");
  } else if (turn.gap_unmarked) {
    merger.SettleOpenKeys(L"events were dropped, and none came after them in time");
  } else if (!turn.emptied) {
    merger.SettleOpenKeys(L"the events waiting were not all read in time");
  } else {
    merger.SettleOpenKeys(L"no event from 2 s after the read came in time");
  }
}

void Capture::Shared::LogOpenKeys(detail::Merger& merger) const {
  const std::optional<detail::SettledKeys> settled = merger.TakeSettledKeys();
  if (settled && log->Enabled(LogLevel::kInfo)) {
    log->Write(LogLevel::kInfo, L"capture",
               settled->none_for.empty()
                   ? std::format(L"open registry keys: {} of {} named, {} refused", settled->named,
                                 settled->read, settled->refused)
                   : std::format(L"open registry keys: none named, {}", settled->none_for));
  }
}

Result<void> Capture::CheckElevated() const { return shared_->sessions->CheckElevated(); }

bool Capture::Stop() {
  Shared& shared = *shared_;
  const Shared::ReplacedRelease release(shared);
  std::unique_lock lock(shared.mutex);
  const steady_clock::time_point deadline = shared.environment.stop_clock() + shared.stop_bound;
  while (shared.phase.load() == CapturePhase::kStarting ||
         shared.phase.load() == CapturePhase::kStopping) {
    const CapturePhase seen = shared.phase.load();
    if (seen == CapturePhase::kStarting) {
      shared.start_stop.request_stop();
    }
    if (!shared.changed.wait_until(lock, deadline,
                                   [&shared, seen] { return shared.phase.load() != seen; })) {
      return false;
    }
  }
  if (shared.phase.load() == CapturePhase::kStopped) {
    return shared.next.complete;
  }
  const bool failed = shared.phase.load() == CapturePhase::kFailed;
  const std::uint64_t id = shared.run_id;
  shared.SetPhaseLocked(CapturePhase::kStopping);
  if (shared.flush_task) {
    shared.flush_task->Cancel();
  }
  lock.unlock();

  bool drained = false;
  std::optional<LossCounts> losses;
  try {
    const bool stopped = shared.sessions->Stop();
    losses = shared.sessions->PollLosses();  // With those the stop returned.
    drained = stopped;                       // Not when the losses are not known.
  } catch (...) {
    shared.log->Write(LogLevel::kWarn, L"capture", L"stop of the sessions failed");
  }

  lock.lock();
  if (losses) {
    shared.next.losses = *losses;
  }
  shared.orders.finish = true;
  shared.orders.drained = drained;
  shared.orders.deadline = deadline - std::min(kMergeEndShare, shared.stop_bound / kEndPart);
  shared.changed.notify_all();
  const bool ended =
      shared.changed.wait_until(lock, deadline, [&shared] { return !shared.merge_running; });
  if (!ended) {
    if (shared.merge_task) {
      shared.merge_task->Cancel();
    }
    ++shared.run_id;  // What that merge still reports is of no run.
  }
  try {
    if (!ended && shared.next.reason.empty()) {
      shared.next.reason = L"the merge did not end in time";
    } else if (!drained && shared.next.reason.empty() && shared.run_id == id) {
      const std::optional<Error> error = shared.sessions->drain_error();
      shared.next.reason =
          error ? error->ToString() : L"a session's last buffers were not delivered";
    }
  } catch (...) {
    shared.next.reason.clear();  // No memory for the text: `complete` tells it.
  }
  shared.next.complete = shared.next.complete && ended && drained && !failed;
  shared.SetPhaseLocked(CapturePhase::kStopped);
  return shared.next.complete;
}

void Capture::Clear() {
  Shared& shared = *shared_;
  const std::int64_t from = shared.environment.now();
  const Shared::ReplacedRelease release(shared);
  const std::scoped_lock lock(shared.mutex);
  // The merge of a stopped capture can still run, but takes no more orders.
  if (shared.merge_running && shared.phase.load() != CapturePhase::kStopped) {
    shared.orders.clear_from = from;
    shared.next.clearing = true;
    shared.changed.notify_all();
    shared.PublishLocked();
    return;
  }
  if (shared.phase.load() != CapturePhase::kStarting) {
    shared.ClearLocked();
  }
}

}  // namespace qi::capture
