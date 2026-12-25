// The capture's two threads: the merge and the flush.

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "capture_run.h"
#include "merge_pump.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/log_sink.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

using std::chrono::milliseconds;
using std::chrono::steady_clock;

constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::uint32_t kErrorOutOfMemory = 14;
constexpr std::uint32_t kErrorInternal = 1359;
constexpr std::int64_t kMillisecondsPerSecond = 1000;
// The merge looks at empty channels again after this long.
constexpr milliseconds kIdleWait{25};
// Records of the window a stop stores between two looks at its bound.
constexpr std::size_t kFlushRecords = detail::MergePump::kTurnStores;
// The flush thread reads the losses every so many flushes: once a second.
constexpr unsigned kFlushesPerLossRead = 4;
constexpr std::wstring_view kEventsLost = L"events were lost or could not be decoded";
constexpr std::wstring_view kCutShort = L"the capture was cut short: the program closes";

// The Win32 code of the exception in flight, for a catch (...) block.
[[nodiscard]] std::uint32_t CurrentExceptionCode() noexcept {
  try {
    throw;
  } catch (const std::bad_alloc&) {
    return kErrorOutOfMemory;
  } catch (...) {
    return kErrorInternal;
  }
}

[[nodiscard]] std::size_t BytesOf(const OpenObjects& open) noexcept {
  std::size_t bytes = (open.processes.capacity() * sizeof(KnownProcess)) +
                      (open.files.capacity() * sizeof(OpenObject));
  for (const OpenObject& file : open.files) {
    bytes += file.name.capacity() * sizeof(wchar_t);
  }
  return bytes;
}

// The channels and open objects `sessions` still has.
[[nodiscard]] MergeBytes BytesHeld(const CaptureSessions& sessions) noexcept {
  MergeBytes bytes;
  try {
    for (const auto& channel : {sessions.manifest_channel(), sessions.kernel_channel()}) {
      bytes.channels += channel ? channel->RetainedBytes() : 0;
    }
    if (const std::shared_ptr<const OpenObjects> open = sessions.open_objects()) {
      bytes.open_objects = BytesOf(*open);
    }
  } catch (...) {
    return bytes;  // A lock failed: what was counted so far.
  }
  return bytes;
}

}  // namespace

// Marks a thread ended when its task is destroyed, whether it ran or the shutdown skipped it. Does
// nothing when the thread was never marked as running.
class Capture::Shared::ThreadMark {
 public:
  ThreadMark(std::shared_ptr<Shared> shared, bool Shared::* running)
      : shared_(std::move(shared)), running_(running) {}
  ThreadMark(const ThreadMark&) = delete;
  ThreadMark& operator=(const ThreadMark&) = delete;
  ThreadMark(ThreadMark&&) noexcept = default;
  ThreadMark& operator=(ThreadMark&&) = delete;
  ~ThreadMark() {
    if (!shared_) {
      return;
    }
    if (running_ == &Shared::merge_running) {
      // While it is still marked: the destructor of Capture waits for the mark, then destroys
      // `sessions`.
      shared_->sessions->ReleaseRecords();
      left_ = BytesHeld(*shared_->sessions);
    }
    const ReplacedRelease release(*shared_);
    const std::scoped_lock lock(shared_->mutex);
    if (!std::exchange(std::invoke(running_, *shared_), false)) {
      return;
    }
    if (running_ == &Shared::merge_running) {
      if (!shared_->merge_reported) {
        // Skipped: the shutdown began before it ran.
        shared_->MergeEndedLocked(false, std::move(skipped_));
      }
      EndMergeLocked();
    }
    shared_->changed.notify_all();
  }

  [[nodiscard]] Shared& shared() const noexcept { return *shared_; }

 private:
  // The merge's memory is freed, and a Clear that came after its last turn is still to do.
  void EndMergeLocked() const noexcept {
    try {
      shared_->next.merge_bytes = left_;
      if (!shared_->EndClearLocked()) {
        shared_->PublishLocked();
      }
    } catch (...) {
      return;  // Without memory for an empty store the rows stay.
    }
  }

  std::shared_ptr<Shared> shared_;
  bool Shared::* running_;
  MergeBytes left_{};
  std::wstring skipped_{kCutShort};  // Made here: the destructor must not allocate.
};

Result<void> Capture::Shared::StartThreads(const std::shared_ptr<Shared>& self,
                                           const std::shared_ptr<Run>& run) {
  // Before the flags: a mark that cannot be made leaves none set.
  ThreadMark merge_mark(self, &Shared::merge_running);
  ThreadMark flush_mark(self, &Shared::flush_running);
  {
    const std::scoped_lock lock(mutex);
    orders = {};
    merge_running = true;
    merge_reported = false;
    flush_running = true;
  }
  const workers::OperationHandle merging = workers->Dedicated(
      L"capture-merge", [mark = std::move(merge_mark), run](const std::stop_token& stop) {
        mark.shared().Merge(*run, stop);
      });
  const workers::OperationHandle flushing = workers->Dedicated(
      L"capture-flush", [mark = std::move(flush_mark)](const std::stop_token& stop) {
        mark.shared().FlushUntilStopped(stop);
      });
  const std::scoped_lock lock(mutex);
  merge_task = merging;
  flush_task = flushing;
  if (merging.status() == workers::OperationStatus::kRefused ||
      flushing.status() == workers::OperationStatus::kRefused) {
    return std::unexpected(Error::Win32(kErrorCancelled, L"start of the capture's threads"));
  }
  return {};
}

void Capture::Shared::CancelThreads() noexcept {
  const std::scoped_lock lock(mutex);
  ++run_id;  // What the merge still reports is of no run.
  for (const std::optional<workers::OperationHandle>& task : {merge_task, flush_task}) {
    if (task) {
      task->Cancel();
    }
  }
}

void Capture::Shared::Merge(Run& run, const std::stop_token& stop) noexcept {
  try {
    detail::MergeOptions options;
    options.frequency = run.clock.frequency;
    options.read_command_line = environment.read_command_line;
    options.await_open_keys = true;
    options.capture_thread = run.starter;
    detail::Merger merger(options, *run.open, run.open->processes, *run.store);
    run.open_bytes = BytesOf(*run.open);
    run.open.reset();
    MergeUntilStopped(run, merger, stop);
  } catch (...) {
    MergeFailed(run.id);
  }
  // The task holds the run until it is destroyed.
  run.manifest.reset();
  run.kernel.reset();
  run.open.reset();
}

void Capture::Shared::MergeUntilStopped(Run& run, detail::Merger& merger,
                                        const std::stop_token& stop) {
  detail::MergePump pump({.kernel = run.kernel.get(), .manifest = run.manifest.get()}, merger,
                         environment.now);
  steady_clock::time_point next_view = steady_clock::now();
  while (!stop.stop_requested()) {
    Orders now_ordered;
    // With a record from before the read of the open keys missing, no name from it is certain.
    std::wstring_view missing =
        sessions->state() == CaptureState::kEnded ? L"a session ended by itself" : L"";
    {
      const std::scoped_lock lock(mutex);
      if (missing.empty() && LostWithoutMarker(next.losses)) {
        missing = kEventsLost;
      }
      now_ordered = std::exchange(orders, {.clear_from = std::nullopt,
                                           .open_keys = std::nullopt,
                                           .finish = orders.finish,
                                           .drained = orders.drained,
                                           .deadline = orders.deadline});
    }
    if (now_ordered.clear_from) {
      ReplaceStore(run, merger, *now_ordered.clear_from);
    }
    if (now_ordered.open_keys) {
      merger.SetOpenKeys(*std::move(now_ordered.open_keys));
    }
    if (!missing.empty() && merger.AwaitsOpenKeys()) {
      merger.SettleOpenKeys(missing);
    }
    const detail::MergePump::Turn turn = pump.Run();
    if (merger.AwaitsOpenKeys()) {
      SettleKeys(run, merger, turn);
    }
    LogOpenKeys(merger);
    if (now_ordered.finish && (turn.emptied || environment.stop_clock() >= now_ordered.deadline)) {
      const bool complete = turn.emptied && FinishStore(run, merger, now_ordered, stop);
      Measure(run, merger);
      MergeEnded(run.id, complete, complete ? L"" : L"the stop's bound came before every row");
      return;
    }
    if (steady_clock::now() >= next_view) {
      Measure(run, merger);
      next_view = steady_clock::now() + kViewPeriod;
    }
    if (turn.idle && !now_ordered.finish) {
      std::unique_lock lock(mutex);
      static_cast<void>(changed.wait_for(lock, stop, kIdleWait, [this] {
        return orders.finish || orders.clear_from.has_value() || orders.open_keys.has_value();
      }));
    }
  }
  Measure(run, merger);
  MergeEnded(run.id, false, std::wstring(kCutShort));
}

void Capture::Shared::SettleKeys(Run& run, detail::Merger& merger,
                                 const detail::MergePump::Turn& turn) {
  if (!run.stopping && phase.load() == CapturePhase::kStopping) {
    run.stopping = turn.safe;
  }
  if (turn.keys_due) {
    // The last poll can be older than the read.
    if (const std::optional<LossCounts> losses = sessions->TryPollLosses()) {
      merger.SettleOpenKeys(LostWithoutMarker(*losses) ? kEventsLost : std::wstring_view());
    }
  } else if (merger.OpenKeysOverdue(turn.safe, run.stopping)) {
    merger.SettleOpenKeys(L"no event from after the read came in time");
  }
}

bool Capture::Shared::FinishStore(Run& run, detail::Merger& merger, const Orders& ordered,
                                  const std::stop_token& stop) const {
  if (merger.AwaitsOpenKeys()) {
    std::wstring_view missing;
    if (!ordered.drained) {
      missing = L"the stop did not get every event";
    } else if (run.manifest->TrailingGap() != 0) {
      missing = L"events were dropped before the stop";
    }
    merger.SettleOpenKeys(missing);
    LogOpenKeys(merger);
  }
  while (merger.Flush(kFlushRecords)) {
    if (stop.stop_requested() || environment.stop_clock() >= ordered.deadline) {
      return false;
    }
  }
  if (ordered.drained) {
    merger.TrailingGap(Channel::kKernel, run.kernel->TrailingGap());
    merger.TrailingGap(Channel::kManifest, run.manifest->TrailingGap());
  }
  return true;
}

void Capture::Shared::ReplaceStore(Run& run, detail::Merger& merger, std::int64_t from) {
  auto store = std::make_shared<EventStore>(run.store->limits());
  merger.SetStore(*store, from);
  run.store = std::move(store);
  const std::scoped_lock lock(mutex);
  if (run.id == run_id) {
    SetStoreLocked(run.store);
  }
}

void Capture::Shared::SetStoreLocked(std::shared_ptr<const EventStore> store) {
  replaced.push_back(next.store);
  next.store = std::move(store);
  ++next.generation;
  next.clearing = orders.clear_from.has_value();  // Another Clear came meanwhile.
}

void Capture::Shared::ClearLocked() {
  if (next.store) {
    SetStoreLocked(std::make_shared<EventStore>(next.store->limits()));
    next.events = 0;
    next.discarded = 0;
    next.retained = {};
    PublishLocked();
  }
}

bool Capture::Shared::EndClearLocked() {
  const bool ordered = std::exchange(orders.clear_from, std::nullopt).has_value();
  // Not ordered: taken by a merge that ended before it had the new store.
  const bool pending = std::exchange(next.clearing, false) || ordered;
  if (pending) {
    ClearLocked();
  }
  return pending;
}

void Capture::Shared::ReleaseReplaced() noexcept {
  try {
    std::vector<std::shared_ptr<const EventStore>> stores;
    {
      const std::scoped_lock lock(mutex);
      stores.swap(replaced);
    }
    if (!stores.empty()) {
      // A pool that refuses the task frees them here.
      static_cast<void>(workers->Submit(
          workers::Pool::kIo, L"capture release",
          [held = std::move(stores)](const std::stop_token& /*stop*/) mutable { held.clear(); }));
    }
  } catch (...) {
    return;  // No thread for the task: they are freed already.
  }
}

void Capture::Shared::Measure(Run& run, const detail::Merger& merger) {
  const std::int64_t now = environment.now();
  const MergeCounters counters = merger.Counters();
  const std::uint64_t dropped = run.manifest->Losses().dropped + run.kernel->Losses().dropped;
  MergeBytes bytes = merger.RetainedBytes();
  bytes.channels = run.manifest->RetainedBytes() + run.kernel->RetainedBytes();
  bytes.open_objects = run.open_bytes;
  const bool ended = sessions->state() == CaptureState::kEnded;
  const std::optional<Error> error = ended ? sessions->ended() : std::nullopt;
  const ReplacedRelease release(*this);
  const std::scoped_lock lock(mutex);
  if (run.id != run_id) {
    return;
  }
  next.events = run.store->Stored();
  next.discarded = run.store->Discarded();
  next.dropped = dropped;
  next.merge = counters;
  next.retained = run.store->RetainedBytes();
  next.merge_bytes = bytes;
  const bool behind = counters.held != 0 && merger.last_time() > 0;
  next.lag = milliseconds(
      behind ? (now - merger.last_time()) * kMillisecondsPerSecond / run.clock.frequency : 0);
  if (ended && phase.load() == CapturePhase::kRunning) {
    next.reason = error ? error->ToString() : L"a session ended";
    next.ended = true;
    SetPhaseLocked(CapturePhase::kEnded);
    return;
  }
  PublishLocked();
}

void Capture::Shared::MergeEnded(std::uint64_t id, bool complete, std::wstring reason) noexcept {
  const std::scoped_lock lock(mutex);
  merge_reported = true;
  if (id == run_id) {
    MergeEndedLocked(complete, std::move(reason));
  }
}

void Capture::Shared::MergeEndedLocked(bool complete, std::wstring reason) noexcept {
  next.complete = complete;
  if (!complete && next.reason.empty()) {  // Else why the capture ended before this.
    next.reason = std::move(reason);
  }
  if (phase.load() != CapturePhase::kStopping) {
    SetPhaseLocked(CapturePhase::kStopped);
  }
}

void Capture::Shared::MergeFailed(std::uint64_t id) noexcept {
  const std::uint32_t error = CurrentExceptionCode();
  std::wstring text;
  try {
    text = L"the merge failed: " + CurrentExceptionText();
  } catch (...) {
    text.clear();  // No memory for the text: the phase tells it.
  }
  log->Write(LogLevel::kError, L"capture",
             text.empty() ? std::wstring_view(L"the merge failed") : std::wstring_view(text));
  bool stop_sessions = false;
  {
    const std::scoped_lock lock(mutex);
    merge_reported = true;
    if (id != run_id) {
      return;
    }
    merge_error = error;
    next.complete = false;
    next.ended = next.ended || phase.load() == CapturePhase::kRunning;
    if (next.reason.empty()) {
      next.reason = std::move(text);
    }
    if (phase.load() == CapturePhase::kStarting) {
      start_stop.request_stop();  // Its read of the open keys is of no use.
    }
    stop_sessions = phase.load() != CapturePhase::kStopping;
    if (stop_sessions) {
      SetPhaseLocked(CapturePhase::kFailed);
    }
    if (flush_task) {
      flush_task->Cancel();
    }
  }
  if (stop_sessions) {
    try {
      static_cast<void>(sessions->Stop());
    } catch (...) {
      log->Write(LogLevel::kWarn, L"capture", L"stop of the sessions failed");
    }
  }
}

void Capture::Shared::FlushUntilStopped(const std::stop_token& stop) {
  std::mutex own;
  std::condition_variable_any never;
  std::unique_lock lock(own);
  for (unsigned beat = 1; !stop.stop_requested(); ++beat) {
    static_cast<void>(never.wait_for(lock, stop, kFlushPeriod, [] { return false; }));
    if (stop.stop_requested()) {
      return;
    }
    static_cast<void>(sessions->TryFlush());
    if (beat % kFlushesPerLossRead == 0) {
      if (const std::optional<LossCounts> losses = sessions->TryPollLosses()) {
        const std::scoped_lock guard(mutex);
        next.losses = *losses;  // The merge's next view carries it.
      }
    }
  }
}

void Capture::Shared::PublishLocked() {
  next.phase = phase.load();
  auto made = std::make_shared<const CaptureView>(next);
  const std::shared_ptr<const CaptureView> last = view.load();
  if (last->store && last->store != next.store) {
    replaced.push_back(last->store);
  }
  view.store(std::move(made));
}

void Capture::Shared::SetPhaseLocked(CapturePhase to) noexcept {
  phase.store(to);
  try {
    if (to == CapturePhase::kStopped) {
      static_cast<void>(EndClearLocked());
    }
    PublishLocked();
  } catch (...) {
    if (spare) {
      spare->phase = to;
      spare->generation = next.generation;
      spare->store = next.store;
      spare->events = next.events;
      spare->discarded = next.discarded;
      spare->dropped = next.dropped;
      spare->ended = next.ended;
      spare->complete = next.complete;
      spare->clock = next.clock;
      view.store(std::move(spare));
    }
  }
  changed.notify_all();
}

}  // namespace qi::capture
