#include "qi/capture/capture_sessions.h"

#include <algorithm>
#include <atomic>
#include <chrono>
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
constexpr std::uint32_t kErrorCancelled = 1223;     // ERROR_CANCELLED
constexpr std::uint32_t kErrorInvalidState = 5023;  // ERROR_INVALID_STATE

}  // namespace

struct CaptureSessions::Shared {
  Shared(workers::Workers& pool, LogSink& sink, std::unique_ptr<CaptureBackend> capture_backend)
      : workers(&pool),
        log(&sink),
        backend(std::move(capture_backend)),
        session_lock(sink, std::wstring(kComponent), L"capture",
                     {.locked = [this] { static_cast<void>(StopLocked()); },
                      .by_name = [this] { return StopByName(); }}) {}

  // One consumer's end, on its thread: the state leaves kStarting or kRunning for kEnded. An end
  // during a stop is the stop's own.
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

  // Queries the losses, stops both sessions, waits for both consumers under one deadline, closes
  // both traces. True when both consumers ended. Under session_lock.
  [[nodiscard]] bool StopLocked() noexcept {
    stopping.store(true);
    ReportLossesLocked();
    for (std::unique_ptr<etw::TraceSession>* session : {&manifest, &kernel}) {
      if (*session) {
        (*session)->Stop();
      }
    }
    // A consumer past the deadline still delivers: its trace is closed below.
    const auto deadline = std::chrono::steady_clock::now() + options.stop_bound;
    bool drained = true;
    for (std::optional<etw::Consumer>* consumer : {&manifest_consumer, &kernel_consumer}) {
      if (*consumer) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        drained = (*consumer)->WaitEnded(std::max(left, std::chrono::milliseconds{0})) && drained;
        consumer->reset();
      }
    }
    manifest.reset();
    kernel.reset();
    state.store(CaptureState::kStopped);
    stopping.store(false);
    return drained;
  }

  // Both sessions by name, outside session_lock: only each spec's kind is read.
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
  std::atomic<bool> stopping{false};  // StopLocked runs: a consumer's end is expected.

  // Under session_lock: held across every session call (Start, Stop, PollLosses).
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
  Shared& shared = *shared_;
  const std::unique_lock lock = shared.session_lock.Lock();
  CaptureState expected = CaptureState::kStopped;
  if (!shared.state.compare_exchange_strong(expected, CaptureState::kStarting)) {
    return std::unexpected(Error::Win32(kErrorInvalidState, L"capture start: not stopped"));
  }
  const auto fail = [&shared](Error error) -> Result<void> {
    static_cast<void>(shared.StopLocked());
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
  const std::unique_lock lock = shared_->session_lock.Lock();
  return shared_->StopLocked();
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
  const std::unique_lock lock = shared_->session_lock.Lock();
  return shared_->LossesLocked();
}

}  // namespace qi::capture
