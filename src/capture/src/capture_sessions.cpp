#include "qi/capture/capture_sessions.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "qi/capture/capture_sink.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/decoders.h"
#include "qi/capture/losses.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/record_channel.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session_backend.h"
#include "qi/etw/session_lock.h"
#include "qi/native/etw_calls.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

constexpr std::wstring_view kComponent = L"capture";
constexpr std::uint32_t kErrorAccessDenied = 5;     // ERROR_ACCESS_DENIED
constexpr std::uint32_t kErrorOutOfMemory = 14;     // ERROR_OUTOFMEMORY: an exception's stand-in.
constexpr std::uint32_t kErrorBusy = 170;           // ERROR_BUSY
constexpr std::uint32_t kErrorCancelled = 1223;     // ERROR_CANCELLED
constexpr std::uint32_t kErrorInvalidState = 5023;  // ERROR_INVALID_STATE

}  // namespace

struct CaptureSessions::Shared {
  // One stop sequence: a second Stop waits for its result.
  struct StopRun {
    std::chrono::steady_clock::time_point deadline;
    std::optional<bool> drained;  // Under view_mutex; set when the sequence ends.
  };

  // What the stop that owns the sequence waits for outside session_lock.
  struct Draining {
    std::optional<etw::Consumer> manifest;
    std::optional<etw::Consumer> kernel;
    std::shared_ptr<StopRun> run;
  };

  enum class Report : std::uint8_t { kYes, kNo };

  Shared(workers::Workers& pool, LogSink& sink, std::unique_ptr<CaptureBackend> capture_backend)
      : workers(&pool),
        log(&sink),
        backend(std::move(capture_backend)),
        session_lock(sink, std::wstring(kComponent), L"capture",
                     {.locked = [this] { ShutdownStopLocked(); },
                      .by_name = [this] { return StopByName(); }}) {}

  // One consumer's end, on its thread: the state leaves kStarting or kRunning for kEnded. An end
  // after a stop began is the stop's own.
  void MarkEnded(const Error& error) noexcept {
    if (stopping.load()) {
      return;
    }
    KeepEnded(error);
    CaptureState current = state.load();
    while ((current == CaptureState::kStarting || current == CaptureState::kRunning) &&
           !state.compare_exchange_weak(current, CaptureState::kEnded)) {
    }
  }

  void KeepEnded(const Error& error) noexcept {
    try {
      const std::scoped_lock lock(view_mutex);
      if (!ended) {
        ended = error;
      }
    } catch (...) {
      return;  // Out of memory copying the text: the state still moves.
    }
  }

  // Queries the losses when `report` says so and stops both sessions. Under session_lock.
  void StopSessionsLocked(Report report) noexcept {
    stopping.store(true);
    if (report == Report::kYes) {
      ReportLossesLocked();
    }
    for (std::unique_ptr<etw::TraceSession>* session : {&manifest, &kernel}) {
      if (*session) {
        (*session)->Stop();
        session->reset();
      }
    }
  }

  // Stops both sessions and closes both traces at once, without the consumer wait: a failed
  // start, shutdown step 4 and the destructor. Under session_lock.
  void CloseLocked(Report report) noexcept {
    StopSessionsLocked(report);
    manifest_consumer.reset();
    kernel_consumer.reset();
    state.store(CaptureState::kStopped);
  }

  // Shutdown step 4 and the destructor, under session_lock. During a Stop's consumer wait the
  // sessions are stopped already; they are stopped by name again, and that Stop closes its traces.
  void ShutdownStopLocked() noexcept {
    if (state.load() == CaptureState::kStopping) {
      try {
        // The sessions are stopped already: a failure here needs no action.
        const Result<void> again = StopByName();
        static_cast<void>(again);
      } catch (...) {
        return;  // Out of memory building a name: that Stop stopped the sessions.
      }
      return;
    }
    CloseLocked(Report::kNo);
  }

  // The first part of a Stop, under session_lock: losses, both sessions stopped, state kStopping.
  [[nodiscard]] Draining BeginStopLocked() {
    Draining draining{.manifest = std::nullopt,
                      .kernel = std::nullopt,
                      .run = std::make_shared<StopRun>(
                          StopRun{.deadline = std::chrono::steady_clock::now() + options.stop_bound,
                                  .drained = std::nullopt})};
    {
      const std::scoped_lock view(view_mutex);
      stop_run = draining.run;
    }
    StopSessionsLocked(Report::kYes);
    draining.manifest = std::move(manifest_consumer);
    draining.kernel = std::move(kernel_consumer);
    manifest_consumer.reset();
    kernel_consumer.reset();
    state.store(CaptureState::kStopping);
    return draining;
  }

  // The rest of a Stop: waits for both consumers under the run's deadline without session_lock,
  // then closes both traces and marks the state stopped under it. True when both ended.
  [[nodiscard]] bool FinishStop(Draining draining) {
    bool drained = true;
    for (std::optional<etw::Consumer>* consumer : {&draining.manifest, &draining.kernel}) {
      if (*consumer) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(
            draining.run->deadline - std::chrono::steady_clock::now());
        drained = (*consumer)->WaitEnded(std::max(left, std::chrono::milliseconds{0})) && drained;
      }
    }
    {
      const std::unique_lock lock = session_lock.Lock();
      // A consumer past the deadline still delivers: closing its trace ends it.
      draining.manifest.reset();
      draining.kernel.reset();
      state.store(CaptureState::kStopped);
    }
    {
      const std::scoped_lock view(view_mutex);
      draining.run->drained = drained;
    }
    stop_done.notify_all();
    return drained;
  }

  // A second Stop: the first one's result, or false when it has none by the first one's deadline
  // plus etw::kStopLockBound.
  [[nodiscard]] bool WaitForStop(const std::shared_ptr<StopRun>& run) {
    std::unique_lock view(view_mutex);
    const bool done = stop_done.wait_until(view, run->deadline + etw::kStopLockBound,
                                           [&run] { return run->drained.has_value(); });
    return done && *run->drained;
  }

  // Both sessions by name, with or without session_lock: only each spec's kind is read.
  [[nodiscard]] Result<void> StopByName() {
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

  // Under session_lock.
  [[nodiscard]] LossCounts LossesLocked() {
    LossCounts counts;
    LossTexts texts;
    for (const std::shared_ptr<RecordChannel>& channel : {manifest_channel, kernel_channel}) {
      if (channel) {
        counts += channel->Losses();
        const LossTexts more = channel->Texts();
        texts.decode_failed = texts.decode_failed ? texts.decode_failed : more.decode_failed;
        texts.decoder_threw = texts.decoder_threw ? texts.decoder_threw : more.decoder_threw;
      }
    }
    for (const std::unique_ptr<etw::TraceSession>* session : {&manifest, &kernel}) {
      if (*session) {
        if (const Result<native::EtwLosses> lost = (*session)->Losses()) {
          counts.events_lost += lost->events_lost;
          counts.buffers_lost += lost->real_time_buffers_lost;
        }
      }
    }
    warnings.Report(counts, texts, *log);
    return counts;
  }

  void ReportLossesLocked() noexcept {
    try {
      static_cast<void>(LossesLocked());
    } catch (...) {
      return;  // Out of memory in a WARN: the counts stay readable.
    }
  }

  workers::Workers* workers;
  LogSink* log;
  std::atomic<CaptureState> state{CaptureState::kStopped};
  // A stop began: a consumer's end is expected. Start clears it.
  std::atomic<bool> stopping{false};

  // Under session_lock: held across every session call (Start, Stop, PollLosses), never across
  // the consumer wait.
  std::unique_ptr<CaptureBackend> backend;
  CaptureOptions options{};
  std::unique_ptr<etw::TraceSession> manifest;
  std::unique_ptr<etw::TraceSession> kernel;
  std::optional<etw::Consumer> manifest_consumer;
  std::optional<etw::Consumer> kernel_consumer;
  LossWarnings warnings;
  etw::SessionLock session_lock;

  // Guards what other threads read; held for no call.
  mutable std::mutex view_mutex;
  std::condition_variable stop_done;  // stop_run's result set.
  std::shared_ptr<StopRun> stop_run;  // The last stop sequence.
  std::optional<Error> ended;
  std::shared_ptr<RecordChannel> manifest_channel;
  std::shared_ptr<RecordChannel> kernel_channel;
  std::shared_ptr<const OpenObjects> open;
};

CaptureSessions::CaptureSessions(workers::Workers& workers, LogSink& log,
                                 std::unique_ptr<CaptureBackend> backend)
    : shared_(std::make_shared<Shared>(workers, log, std::move(backend))) {
  shared_->session_lock.StopAtShutdown(workers, L"capture sessions", shared_);
}

CaptureSessions::~CaptureSessions() { shared_->session_lock.StopAll(); }

Result<void> CaptureSessions::Start(const CaptureOptions& options, const std::stop_token& stop) {
  const std::shared_ptr<Shared> owner = shared_;
  Shared& shared = *owner;
  const std::unique_lock lock = shared.session_lock.Lock();
  CaptureState expected = CaptureState::kStopped;
  if (!shared.state.compare_exchange_strong(expected, CaptureState::kStarting)) {
    if (expected == CaptureState::kStopping) {
      return std::unexpected(Error::Win32(kErrorBusy, L"capture start: a stop is in progress"));
    }
    return std::unexpected(Error::Win32(kErrorInvalidState, L"capture start: not stopped"));
  }
  // A consumer of the last capture that outlived its stop reports nothing into this one.
  shared.stopping.store(false);
  const auto fail = [&shared](Error error) -> Result<void> {
    shared.CloseLocked(Shared::Report::kYes);
    return std::unexpected(std::move(error));
  };
  try {
    shared.options = options;
    shared.warnings = LossWarnings();
    {
      const std::scoped_lock view(shared.view_mutex);
      shared.ended.reset();
    }
    if (!shared.backend->Elevated()) {
      return fail(Error::Win32(kErrorAccessDenied, L"capture: administrator rights needed"));
    }
    auto open = std::make_shared<const OpenObjects>(shared.backend->ReadOpenObjects(stop));
    if (stop.stop_requested()) {
      return fail(Error::Win32(kErrorCancelled, L"capture start canceled"));
    }
    auto manifest_channel = std::make_shared<RecordChannel>(options.manifest_channel);
    auto kernel_channel = std::make_shared<RecordChannel>(options.kernel_channel);
    {
      const std::scoped_lock view(shared.view_mutex);
      shared.manifest_channel = manifest_channel;
      shared.kernel_channel = kernel_channel;
      shared.open = std::move(open);
    }
    Result<std::unique_ptr<etw::TraceSession>> manifest =
        shared.backend->Start(ManifestSessionSpec(options));
    if (!manifest) {
      return fail(manifest.error());
    }
    shared.manifest = *std::move(manifest);
    Result<std::unique_ptr<etw::TraceSession>> kernel =
        shared.backend->Start(KernelSessionSpec(options));
    if (!kernel) {
      return fail(kernel.error());
    }
    shared.kernel = *std::move(kernel);
    const std::weak_ptr<Shared> weak = owner;
    const auto ended = [weak](const Error& error) {
      if (const std::shared_ptr<Shared> alive = weak.lock()) {
        alive->MarkEnded(error);
      }
    };
    Result<std::shared_ptr<etw::TraceSource>> manifest_source =
        shared.manifest->Open(std::make_shared<CaptureSink>(
            ManifestDecoders(), shared.backend->Layouts(), manifest_channel));
    if (!manifest_source) {
      return fail(manifest_source.error());
    }
    Result<std::shared_ptr<etw::TraceSource>> kernel_source = shared.kernel->Open(
        std::make_shared<CaptureSink>(KernelDecoders(), shared.backend->Layouts(), kernel_channel));
    if (!kernel_source) {
      return fail(kernel_source.error());
    }
    Result<etw::Consumer> manifest_consumer =
        etw::Consumer::Start(*shared.workers, L"manifest", *std::move(manifest_source), ended);
    if (!manifest_consumer) {
      return fail(manifest_consumer.error());
    }
    shared.manifest_consumer = *std::move(manifest_consumer);
    Result<etw::Consumer> kernel_consumer =
        etw::Consumer::Start(*shared.workers, L"kernel", *std::move(kernel_source), ended);
    if (!kernel_consumer) {
      return fail(kernel_consumer.error());
    }
    shared.kernel_consumer = *std::move(kernel_consumer);
    if (Result<void> enabled = shared.manifest->EnableProviders(); !enabled) {
      return fail(enabled.error());
    }
  } catch (...) {
    return fail(Error::Win32(kErrorOutOfMemory, L"capture start: " + CurrentExceptionText()));
  }
  expected = CaptureState::kStarting;
  if (!shared.state.compare_exchange_strong(expected, CaptureState::kRunning)) {
    std::optional<Error> why = ended();
    return fail(why ? *why : Error::Win32(kErrorCancelled, L"capture start: a consumer ended"));
  }
  return {};
}

bool CaptureSessions::Stop() {
  const std::shared_ptr<Shared> owner = shared_;
  std::optional<Shared::Draining> draining;
  std::shared_ptr<Shared::StopRun> joined;
  {
    const std::unique_lock lock = owner->session_lock.Lock();
    switch (owner->state.load()) {
      case CaptureState::kStopped:
        return true;
      case CaptureState::kStopping: {
        const std::scoped_lock view(owner->view_mutex);
        joined = owner->stop_run;
        break;
      }
      default:
        draining = owner->BeginStopLocked();
        break;
    }
  }
  if (joined) {
    return owner->WaitForStop(joined);
  }
  return owner->FinishStop(*std::move(draining));
}

CaptureState CaptureSessions::state() const noexcept { return shared_->state.load(); }

std::optional<Error> CaptureSessions::ended() const {
  const std::scoped_lock lock(shared_->view_mutex);
  return shared_->ended;
}

std::shared_ptr<RecordChannel> CaptureSessions::manifest_channel() const {
  const std::scoped_lock lock(shared_->view_mutex);
  return shared_->manifest_channel;
}

std::shared_ptr<RecordChannel> CaptureSessions::kernel_channel() const {
  const std::scoped_lock lock(shared_->view_mutex);
  return shared_->kernel_channel;
}

std::shared_ptr<const OpenObjects> CaptureSessions::open_objects() const {
  const std::scoped_lock lock(shared_->view_mutex);
  return shared_->open;
}

LossCounts CaptureSessions::PollLosses() {
  const std::shared_ptr<Shared> owner = shared_;
  const std::unique_lock lock = owner->session_lock.Lock();
  return owner->LossesLocked();
}

}  // namespace qi::capture
