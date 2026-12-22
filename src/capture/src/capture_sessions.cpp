#include "qi/capture/capture_sessions.h"

#include <atomic>
#include <chrono>
#include <exception>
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
#include "qi/native/etw_calls.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

constexpr std::wstring_view kComponent = L"capture";
constexpr std::uint32_t kErrorAccessDenied = 5;     // ERROR_ACCESS_DENIED
constexpr std::uint32_t kErrorOutOfMemory = 14;     // ERROR_OUTOFMEMORY: an exception's stand-in.
constexpr std::uint32_t kErrorCancelled = 1223;     // ERROR_CANCELLED
constexpr std::uint32_t kErrorInvalidState = 5023;  // ERROR_INVALID_STATE
// How long shutdown step 4 waits for a session call to return before it stops by name.
constexpr std::chrono::seconds kStopLockBound{1};
// How long a stop waits for each consumer's ProcessTrace to return once its trace is closed.
constexpr std::chrono::seconds kConsumerJoinBound{5};

}  // namespace

struct CaptureSessions::Shared {
  Shared(workers::Workers& pool, LogSink& sink, std::unique_ptr<CaptureBackend> capture_backend)
      : workers(&pool), log(&sink), backend(std::move(capture_backend)) {}

  // One consumer's end, on its thread: the state leaves kStarting or kRunning for kEnded.
  void MarkEnded(const Error& error) noexcept {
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

  // Closes both traces, waits for both consumers, stops both sessions. Under `mutex`.
  void StopLocked() noexcept {
    for (std::optional<etw::Consumer>* consumer : {&manifest_consumer, &kernel_consumer}) {
      if (*consumer) {
        (*consumer)->Close();
      }
    }
    for (std::optional<etw::Consumer>* consumer : {&manifest_consumer, &kernel_consumer}) {
      if (*consumer) {
        static_cast<void>((*consumer)->WaitEnded(kConsumerJoinBound));
        consumer->reset();
      }
    }
    ReportLossesLocked();
    for (std::unique_ptr<CaptureSession>* session : {&manifest, &kernel}) {
      if (*session) {
        (*session)->Stop();
        session->reset();
      }
    }
    state.store(CaptureState::kStopped);
  }

  // Shutdown step 4 and the destructor: a worker still inside a session call past
  // kStopLockBound keeps the lock, and both sessions are stopped by name instead.
  void StopAll() noexcept {
    try {
      std::unique_lock lock(mutex, std::defer_lock);
      if (lock.try_lock_for(kStopLockBound)) {
        StopLocked();
        return;
      }
      std::wstring outcome;
      for (const etw::SessionSpec& spec :
           {ManifestSessionSpec(options), KernelSessionSpec(options)}) {
        const Result<void> stopped = backend->StopByName(spec);
        outcome += spec.kind + L" " +
                   (stopped ? std::wstring(L"stopped") : stopped.error().ToString()) + L"; ";
      }
      log->Write(LogLevel::kWarn, kComponent,
                 L"capture: a session call has not returned; stop by name: " + outcome);
    } catch (...) {
      return;  // Out of memory in the log line: the sessions were stopped.
    }
  }

  // Under `mutex`.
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
    for (const std::unique_ptr<CaptureSession>* session : {&manifest, &kernel}) {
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

  // Held across every session call: Start, Stop, PollLosses; StopAll waits kStopLockBound.
  std::timed_mutex mutex;
  std::unique_ptr<CaptureBackend> backend;
  CaptureOptions options{};
  std::unique_ptr<CaptureSession> manifest;
  std::unique_ptr<CaptureSession> kernel;
  std::optional<etw::Consumer> manifest_consumer;
  std::optional<etw::Consumer> kernel_consumer;
  LossWarnings warnings;

  // Guards what other threads read; held for no call.
  mutable std::mutex view_mutex;
  std::optional<Error> ended;
  std::shared_ptr<RecordChannel> manifest_channel;
  std::shared_ptr<RecordChannel> kernel_channel;
  std::shared_ptr<const OpenObjects> open;
};

CaptureSessions::CaptureSessions(workers::Workers& workers, LogSink& log,
                                 std::unique_ptr<CaptureBackend> backend)
    : shared_(std::make_shared<Shared>(workers, log, std::move(backend))) {
  workers.AddShutdownStep(workers::Phase::kStopSessions, L"capture sessions",
                          [shared = shared_] { shared->StopAll(); });
}

CaptureSessions::~CaptureSessions() { shared_->StopAll(); }

Result<void> CaptureSessions::Start(const CaptureOptions& options, const std::stop_token& stop) {
  Shared& shared = *shared_;
  const std::scoped_lock lock(shared.mutex);
  CaptureState expected = CaptureState::kStopped;
  if (!shared.state.compare_exchange_strong(expected, CaptureState::kStarting)) {
    return std::unexpected(Error::Win32(kErrorInvalidState, L"capture start: not stopped"));
  }
  const auto fail = [&shared](Error error) -> Result<void> {
    shared.StopLocked();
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
    Result<std::unique_ptr<CaptureSession>> manifest =
        shared.backend->Start(ManifestSessionSpec(options));
    if (!manifest) {
      return fail(manifest.error());
    }
    shared.manifest = *std::move(manifest);
    Result<std::unique_ptr<CaptureSession>> kernel =
        shared.backend->Start(KernelSessionSpec(options));
    if (!kernel) {
      return fail(kernel.error());
    }
    shared.kernel = *std::move(kernel);
    const std::weak_ptr<Shared> weak = shared_;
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
  } catch (const std::exception&) {
    return fail(Error::Win32(kErrorOutOfMemory, L"capture start: " + CurrentExceptionText()));
  }
  expected = CaptureState::kStarting;
  if (!shared.state.compare_exchange_strong(expected, CaptureState::kRunning)) {
    std::optional<Error> why = ended();
    return fail(why ? *why : Error::Win32(kErrorCancelled, L"capture start: a consumer ended"));
  }
  return {};
}

void CaptureSessions::Stop() {
  const std::scoped_lock lock(shared_->mutex);
  shared_->StopLocked();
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
  const std::scoped_lock lock(shared_->mutex);
  return shared_->LossesLocked();
}

}  // namespace qi::capture
