// The capture's two threads: the merge and the flush.

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "capture_run.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/log_sink.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

using std::chrono::milliseconds;
using std::chrono::steady_clock;

constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::int64_t kMillisecondsPerSecond = 1000;
// The merge looks at empty channels again after this long.
constexpr milliseconds kIdleWait{25};
// Records one turn takes from a channel, and stores of the window at a stop, between two looks at
// the orders.
constexpr std::size_t kTurnRecords = 65536;
// The flush thread reads the losses every so many flushes: once a second.
constexpr unsigned kFlushesPerLossRead = 4;
constexpr std::wstring_view kCutShort = L"the capture was cut short: the program closes";

}  // namespace

// Marks a thread ended when its task is destroyed, whether it ran or the shutdown skipped it.
class Capture::Shared::ThreadMark {
 public:
  ThreadMark(std::shared_ptr<Shared> shared, bool Shared::* running)
      : shared_(std::move(shared)), running_(running) {}
  ThreadMark(const ThreadMark&) = delete;
  ThreadMark& operator=(const ThreadMark&) = delete;
  ThreadMark(ThreadMark&&) noexcept = default;
  ThreadMark& operator=(ThreadMark&&) = delete;
  ~ThreadMark() {
    if (shared_) {
      const std::scoped_lock lock(shared_->mutex);
      std::invoke(running_, *shared_) = false;
      if (running_ == &Shared::merge_running && !shared_->merge_reported) {
        // Skipped: the shutdown began before it ran.
        shared_->MergeEndedLocked(false, std::move(skipped_));
      }
      shared_->changed.notify_all();
    }
  }

  [[nodiscard]] Shared& shared() const noexcept { return *shared_; }

 private:
  std::shared_ptr<Shared> shared_;
  bool Shared::* running_;
  std::wstring skipped_{kCutShort};  // Made here: the destructor must not allocate.
};

Result<void> Capture::Shared::StartThreads(const std::shared_ptr<Shared>& self,
                                           const std::shared_ptr<Run>& run) {
  {
    const std::scoped_lock lock(mutex);
    orders = {};
    merge_running = true;
    merge_reported = false;
    flush_running = true;
  }
  ThreadMark merge_mark(self, &Shared::merge_running);
  ThreadMark flush_mark(self, &Shared::flush_running);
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
    detail::Merger merger(options, *run.open, run.open->processes, *run.store);
    run.open.reset();
    MergeUntilStopped(run, merger, stop);
  } catch (...) {
    MergeFailed(run.id);
  }
}

void Capture::Shared::MergeUntilStopped(Run& run, detail::Merger& merger,
                                        const std::stop_token& stop) {
  std::array<std::int64_t, kChannels> last{};
  steady_clock::time_point next_view = steady_clock::now();
  while (!stop.stop_requested()) {
    Orders now_ordered;
    {
      const std::scoped_lock lock(mutex);
      now_ordered = orders;
      orders.clear_from.reset();
    }
    if (now_ordered.clear_from) {
      ReplaceStore(run, merger, *now_ordered.clear_from);
    }
    const std::int64_t now = environment.now();  // Before the channels are read.
    const bool emptied = Drain(run, merger, last);
    merger.Advance(emptied ? now : std::min({now, last.front(), last.back()}));
    if (now_ordered.finish && (emptied || steady_clock::now() >= now_ordered.deadline)) {
      const bool complete = emptied && FinishStore(run, merger, now_ordered, stop);
      Measure(run, merger);
      MergeEnded(run.id, complete, complete ? L"" : L"the stop's bound came before every row");
      return;
    }
    if (steady_clock::now() >= next_view) {
      Measure(run, merger);
      next_view = steady_clock::now() + kViewPeriod;
    }
    if (emptied && !now_ordered.finish) {
      std::unique_lock lock(mutex);
      static_cast<void>(changed.wait_for(lock, stop, kIdleWait, [this] {
        return orders.finish || orders.clear_from.has_value();
      }));
    }
  }
  Measure(run, merger);
  MergeEnded(run.id, false, std::wstring(kCutShort));
}

bool Capture::Shared::Drain(Run& run, detail::Merger& merger,
                            std::array<std::int64_t, kChannels>& last) {
  bool emptied = true;
  const auto drain = [&](RecordChannel& channel, Channel which) {
    std::int64_t& latest = last.at(static_cast<std::size_t>(which));
    latest = std::numeric_limits<std::int64_t>::max();
    std::int64_t time = latest;
    for (std::size_t i = 0; i < kTurnRecords; ++i) {
      if (!channel.TryPop([&](const RawRecord& record, const PartReader& parts) {
            time = record.time;
            merger.Add(which, record, parts);
          })) {
        return;
      }
    }
    latest = time;  // More may be queued: nothing newer than this is safe to store.
    emptied = false;
  };
  drain(*run.kernel, Channel::kKernel);
  drain(*run.manifest, Channel::kManifest);
  return emptied;
}

bool Capture::Shared::FinishStore(Run& run, detail::Merger& merger, const Orders& ordered,
                                  const std::stop_token& stop) {
  while (merger.Flush(kTurnRecords)) {
    if (stop.stop_requested() || steady_clock::now() >= ordered.deadline) {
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
    ++next.generation;
    next.store = run.store;
  }
}

void Capture::Shared::Measure(Run& run, const detail::Merger& merger) {
  const std::int64_t now = environment.now();
  const MergeCounters counters = merger.Counters();
  const std::uint64_t dropped = run.manifest->Losses().dropped + run.kernel->Losses().dropped;
  const bool ended = sessions->state() == CaptureState::kEnded;
  const std::optional<Error> error = ended ? sessions->ended() : std::nullopt;
  const std::scoped_lock lock(mutex);
  if (run.id != run_id) {
    return;
  }
  next.events = run.store->Stored();
  next.discarded = run.store->Discarded();
  next.dropped = dropped;
  next.merge = counters;
  next.retained = run.store->RetainedBytes();
  const bool behind = counters.held != 0 && merger.last_time() > 0;
  next.lag = milliseconds(
      behind ? (now - merger.last_time()) * kMillisecondsPerSecond / run.clock.frequency : 0);
  if (ended && phase.load() == CapturePhase::kRunning) {
    next.reason = error ? error->ToString() : L"a session ended";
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
  if (!complete) {
    next.reason = std::move(reason);
  }
  if (phase.load() != CapturePhase::kStopping) {
    SetPhaseLocked(CapturePhase::kStopped);
  }
}

void Capture::Shared::MergeFailed(std::uint64_t id) noexcept {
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
    next.complete = false;
    next.reason = std::move(text);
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
  view.store(std::make_shared<const CaptureView>(next));
}

void Capture::Shared::SetPhaseLocked(CapturePhase to) noexcept {
  phase.store(to);
  try {
    PublishLocked();
  } catch (...) {
    if (spare) {
      spare->phase = to;
      spare->generation = next.generation;
      spare->store = next.store;
      spare->events = next.events;
      spare->discarded = next.discarded;
      spare->dropped = next.dropped;
      spare->complete = next.complete;
      spare->clock = next.clock;
      view.store(std::move(spare));
    }
  }
  changed.notify_all();
}

}  // namespace qi::capture
