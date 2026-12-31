#include <wil/resource.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "capture_shared.h"
#include "qi/capture/capture_sessions.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/event.h"
#include "qi/capture/header_processes.h"
#include "qi/capture/losses.h"
#include "qi/capture/record_channel.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/etw/session_lock.h"
#include "qi/native/etw_owners.h"

namespace qi::capture {
namespace {

constexpr std::wstring_view kComponent = L"capture";

// Whether both consumers' tasks have returned by `deadline`, each ended by its session's stop, not
// by a close or a failure; false when the wait fails. The first failure goes to `error`.
[[nodiscard]] bool BothDrained(const std::optional<etw::Consumer>& manifest,
                               const std::optional<etw::Consumer>& kernel,
                               std::chrono::steady_clock::time_point deadline,
                               std::optional<Error>& error) noexcept {
  try {
    bool drained = true;
    for (const std::optional<etw::Consumer>* consumer : {&manifest, &kernel}) {
      if (*consumer) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        const bool ended = (*consumer)->WaitEnded(std::max(left, std::chrono::milliseconds{0}));
        const std::optional<Error> failure =
            ended ? (*consumer)->Failure() : std::optional<Error>();
        drained = ended && (*consumer)->Drained() && !failure && drained;
        if (failure && !error) {
          error = failure;
        }
      }
    }
    return drained;
  } catch (...) {
    return false;
  }
}

// Stops `session`, if there is one, keeps its final losses in `losses`, and releases it.
void Release(std::unique_ptr<etw::TraceSession> session, std::wstring_view kind, LogSink& log,
             native::EtwLosses& losses) noexcept {
  if (session) {
    losses = etw::StopSession(*session, kind, log, kComponent).value_or(losses);
  }
}

// `lock`'s mutex held, or nothing held when locking fails.
[[nodiscard]] std::unique_lock<std::timed_mutex> LockIfPossible(etw::SessionLock& lock) noexcept {
  try {
    return lock.Lock();
  } catch (...) {
    return {};
  }
}

}  // namespace

CaptureSessions::Shared::Shared(workers::Workers& pool, LogSink& sink,
                                std::unique_ptr<CaptureBackend> capture_backend)
    : workers(&pool),
      log(&sink),
      backend(std::move(capture_backend)),
      key_rundown(pool, sink, backend),
      session_lock(sink, std::wstring(kComponent), L"capture",
                   {.locked = [this] { ShutdownStopLocked(); },
                    .by_name = [this] { return StopByName(); }}) {}

void CaptureSessions::Shared::MarkEnded(std::uint64_t mine, Channel from,
                                        const Error& error) noexcept {
  MarkAttached(mine, from);
  try {
    // BeginStartLocked takes the same mutex: the generation cannot advance to a new start between
    // the check and the exchange.
    const std::scoped_lock lock(view_mutex);
    if (mine != generation.load()) {
      return;
    }
    CaptureState current = state.load();
    while ((current == CaptureState::kStarting || current == CaptureState::kRunning) &&
           !state.compare_exchange_weak(current, CaptureState::kEnded)) {
    }
    if (!ended) {
      ended = error;
    }
  } catch (...) {
    return;  // Out of memory copying the text: the state has moved.
  }
}

void CaptureSessions::Shared::MarkCalling(std::uint64_t mine, Channel from) noexcept {
  try {
    const std::scoped_lock lock(view_mutex);
    if (mine == generation.load()) {
      attaching.at(static_cast<std::size_t>(from)).called = std::chrono::steady_clock::now();
    }
  } catch (...) {
    return;  // The lock failed: a stop counts from its own start.
  }
  attached.notify_all();
}

void CaptureSessions::Shared::MarkAttached(std::uint64_t mine, Channel from) noexcept {
  try {
    const std::scoped_lock lock(view_mutex);
    if (mine == generation.load()) {
      attaching.at(static_cast<std::size_t>(from)).done = true;
    }
  } catch (...) {
    return;  // The lock failed: a stop waits to its bound.
  }
  attached.notify_all();
}

CaptureSessions::Shared::AttachWait CaptureSessions::Shared::AttachWaitLocked(
    std::chrono::steady_clock::time_point called) const {
  return {.generation = generation.load(),
          .begun = std::chrono::steady_clock::now(),
          .limit = called + (options.stop_bound / 2),
          .bound = options.attach_bound};
}

void CaptureSessions::Shared::WaitForAttach(const AttachWait& wait) {
  std::unique_lock view(view_mutex);
  ++waiting_stops;
  const auto waited = wil::scope_exit([this]() noexcept { --waiting_stops; });
  while (generation.load() == wait.generation) {
    auto until = wait.begun;
    for (const Attaching& consumer : attaching) {
      if (!consumer.done) {
        until = std::max(until, consumer.called.value_or(wait.begun) + wait.bound);
      }
    }
    until = std::min(until, wait.limit);
    if (std::chrono::steady_clock::now() >= until) {
      break;
    }
    attached.wait_until(view, until);
  }
}

void CaptureSessions::Shared::StopSessionsLocked() noexcept {
  generation.fetch_add(1);
  start_canceler.request_stop();
  Release(std::move(manifest), kManifestSessionKind, *log, manifest_losses);
  Release(std::move(kernel), kKernelSessionKind, *log, kernel_losses);
  manifest.reset();
  kernel.reset();
}

void CaptureSessions::Shared::CloseLocked(Report report) noexcept {
  StopSessionsLocked();
  std::optional<Error> failure;
  last_drained.store(
      BothDrained(manifest_consumer, kernel_consumer, std::chrono::steady_clock::now(), failure));
  KeepDrainError(std::move(failure));
  manifest_consumer.reset();
  kernel_consumer.reset();
  if (report == Report::kYes) {
    ReportLossesLocked();
  }
  state.store(CaptureState::kStopped);
}

void CaptureSessions::Shared::KeepDrainError(std::optional<Error> error) noexcept {
  try {
    const std::scoped_lock view(view_mutex);
    drain_error = std::move(error);
  } catch (...) {
    return;  // The lock failed: the stop still reads as not drained.
  }
}

void CaptureSessions::Shared::AbandonStart(std::uint64_t mine) noexcept {
  const std::unique_lock<std::timed_mutex> lock = LockIfPossible(session_lock);
  if (lock.owns_lock() && StartIsCurrentLocked(mine)) {
    CloseLocked(Report::kNo);
  }
}

void CaptureSessions::Shared::ShutdownStopLocked() noexcept {
  switch (state.load()) {
    case CaptureState::kStopped:
      return;
    case CaptureState::kStopping:
      try {
        // The sessions are stopped already: a failure here needs no action.
        const Result<void> again = StopByName();
        static_cast<void>(again);
      } catch (...) {
        return;  // Out of memory building a name: that Stop stopped the sessions.
      }
      return;
    default:
      CloseLocked(Report::kNo);
      return;
  }
}

CaptureSessions::Shared::Draining CaptureSessions::Shared::BeginStopLocked(
    std::chrono::steady_clock::time_point begun) {
  Draining draining{.manifest = std::nullopt,
                    .kernel = std::nullopt,
                    .run = std::make_shared<StopRun>(
                        StopRun{.deadline = begun + options.stop_bound, .drained = std::nullopt})};
  {
    const std::scoped_lock view(view_mutex);
    stop_run = draining.run;
  }
  StopSessionsLocked();
  draining.manifest = std::move(manifest_consumer);
  draining.kernel = std::move(kernel_consumer);
  manifest_consumer.reset();
  kernel_consumer.reset();
  state.store(CaptureState::kStopping);
  return draining;
}

bool CaptureSessions::Shared::FinishStop(Draining draining) noexcept {
  std::optional<Error> failure;
  const bool drained =
      BothDrained(draining.manifest, draining.kernel, draining.run->deadline, failure);
  KeepDrainError(std::move(failure));
  {
    const std::unique_lock<std::timed_mutex> lock = LockIfPossible(session_lock);
    // A consumer past the deadline still delivers: closing its trace ends it.
    draining.manifest.reset();
    draining.kernel.reset();
    if (lock.owns_lock()) {
      ReportLossesLocked();
      ReportHeadersLocked();
    }
    // The result before the state: a Stop that finds kStopped returns it.
    last_drained.store(drained);
    try {
      const std::scoped_lock view(view_mutex);
      draining.run->drained = drained;
    } catch (...) {
      last_drained.store(false);  // A joined Stop then returns false at its bound.
    }
    state.store(CaptureState::kStopped);
  }
  stop_done.notify_all();
  return drained;
}

bool CaptureSessions::Shared::WaitForStop(const std::shared_ptr<StopRun>& run) {
  std::unique_lock view(view_mutex);
  ++waiting_stops;
  const bool done = stop_done.wait_until(view, run->deadline + etw::kStopLockBound,
                                         [&run] { return run->drained.has_value(); });
  --waiting_stops;
  return done && *run->drained;
}

Result<void> CaptureSessions::Shared::StopByName() {
  const CaptureOptions defaults;
  Result<void> first;
  for (const etw::SessionSpec& spec :
       {ManifestSessionSpec(defaults), KernelSessionSpec(defaults)}) {
    Result<void> stopped = backend->StopByName(spec);
    if (!stopped && first) {
      first = std::move(stopped);
    }
  }
  return first;
}

LossCounts CaptureSessions::Shared::ChannelLosses() const noexcept {
  LossCounts counts = released_losses;
  for (const RecordChannel* channel : {manifest_channel.get(), kernel_channel.get()}) {
    counts += channel != nullptr ? channel->Losses() : LossCounts{};
  }
  return counts;
}

LossTexts CaptureSessions::Shared::ChannelTexts() const {
  LossTexts texts = released_texts;
  for (const RecordChannel* channel : {manifest_channel.get(), kernel_channel.get()}) {
    if (channel != nullptr) {
      const LossTexts more = channel->Texts();
      texts.decode_failed = texts.decode_failed ? texts.decode_failed : more.decode_failed;
      texts.decoder_threw = texts.decoder_threw ? texts.decoder_threw : more.decoder_threw;
    }
  }
  return texts;
}

LossCounts CaptureSessions::Shared::LossesLocked() {
  LossCounts counts;
  LossTexts texts;
  {
    const std::scoped_lock view(view_mutex);
    counts = ChannelLosses();
    texts = ChannelTexts();
  }
  if (manifest) {
    manifest_losses = manifest->Losses().value_or(manifest_losses);
  }
  if (kernel) {
    kernel_losses = kernel->Losses().value_or(kernel_losses);
  }
  for (const native::EtwLosses& lost : {manifest_losses, kernel_losses}) {
    counts.events_lost += lost.events_lost;
    counts.buffers_lost += lost.real_time_buffers_lost;
  }
  warnings.Report(counts, texts, *log);
  return counts;
}

void CaptureSessions::Shared::ReportLossesLocked() noexcept {
  try {
    static_cast<void>(LossesLocked());
  } catch (...) {
    return;  // Out of memory in a WARN: the counts stay readable.
  }
}

void CaptureSessions::Shared::ReportHeadersLocked() noexcept {
  try {
    const std::shared_ptr<HeaderProcesses> counted = std::exchange(headers, nullptr);
    const std::wstring text = counted ? counted->Text() : std::wstring();
    if (!text.empty() && log->Enabled(LogLevel::kInfo)) {
      log->Write(LogLevel::kInfo, L"capture",
                 L"events logged by the process they name / by System / by another: " + text);
    }
  } catch (...) {
    return;  // Out of memory: the capture is not changed by it.
  }
}

}  // namespace qi::capture
