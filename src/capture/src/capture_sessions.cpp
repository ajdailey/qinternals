#include "qi/capture/capture_sessions.h"

#include <wil/resource.h>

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
#include <string_view>
#include <utility>

#include "capture_shared.h"
#include "qi/capture/capture_sink.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/decoders.h"
#include "qi/capture/event.h"
#include "qi/capture/header_processes.h"
#include "qi/capture/key_block_names.h"
#include "qi/capture/losses.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/record_channel.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/consumer.h"
#include "qi/etw/schema_cache.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/etw/session_lock.h"
#include "qi/native/etw_calls.h"

namespace qi::capture {
namespace {

constexpr std::uint32_t kErrorElevation = 740;      // ERROR_ELEVATION_REQUIRED
constexpr std::uint32_t kErrorOutOfMemory = 14;     // ERROR_OUTOFMEMORY: an exception's stand-in.
constexpr std::uint32_t kErrorBusy = 170;           // ERROR_BUSY
constexpr std::uint32_t kErrorCancelled = 1223;     // ERROR_CANCELLED
constexpr std::uint32_t kErrorInvalidState = 5023;  // ERROR_INVALID_STATE

[[nodiscard]] Error Canceled() { return Error::Win32(kErrorCancelled, L"capture start canceled"); }

[[nodiscard]] Result<void> ElevatedFor(CaptureBackend& backend) {
  return backend.Elevated() ? Result<void>()
                            : std::unexpected(Error::Win32(
                                  kErrorElevation, L"capture: administrator rights needed"));
}

// `lookup` with a WARN before each call: the schema cache makes one per kernel event kind without a
// built-in layout, and it can hold the consumer for seconds.
[[nodiscard]] etw::LayoutLookup Warned(etw::LayoutLookup lookup, LogSink& log) {
  return [lookup = std::move(lookup), &log](const native::EtwEvent& event) {
    const std::wstring_view event_class = event.provider == etw::kFileIoClass     ? L"FileIo"
                                          : event.provider == etw::kRegistryClass ? L"Registry"
                                          : event.provider == etw::kProcessClass  ? L"Process"
                                                                                  : L"other";
    log.Write(LogLevel::kWarn, L"capture",
              std::format(L"no built-in layout for kernel event {} opcode {} version {}: asking "
                          L"Windows, which can delay the capture",
                          event_class, event.opcode, event.version));
    return lookup(event);
  };
}

// The open-handle snapshot of a start, or why there is none. Without session_lock.
[[nodiscard]] Result<std::shared_ptr<const OpenObjects>> ReadSnapshot(CaptureBackend& backend,
                                                                      const std::stop_token& stop) {
  try {
    if (const Result<void> elevated = ElevatedFor(backend); !elevated) {
      return std::unexpected(elevated.error());
    }
    auto open = std::make_shared<const OpenObjects>(backend.ReadOpenObjects(stop));
    if (stop.stop_requested()) {
      return std::unexpected(Canceled());
    }
    return open;
  } catch (...) {
    return std::unexpected(
        Error::Win32(kErrorOutOfMemory, L"capture start: " + CurrentExceptionText()));
  }
}

}  // namespace

std::uint64_t CaptureSessions::Shared::BeginStartLocked(const CaptureOptions& with,
                                                        const std::stop_source& canceler) {
  options = with;
  start_canceler = canceler;
  warnings = LossWarnings();
  flush_warned = false;
  manifest_losses = {};
  kernel_losses = {};
  headers = std::make_shared<HeaderProcesses>();
  // MarkEnded checks its generation under the same mutex.
  const std::scoped_lock view(view_mutex);
  ended.reset();
  drain_error.reset();
  attaching = {};
  filter = {};
  manifest_channel.reset();
  kernel_channel.reset();
  open.reset();
  released_losses = {};
  released_texts = {};
  state.store(CaptureState::kStarting);
  return generation.fetch_add(1) + 1;
}

bool CaptureSessions::Shared::StartIsCurrentLocked(std::uint64_t mine) const noexcept {
  return state.load() == CaptureState::kStarting && generation.load() == mine;
}

Result<void> CaptureSessions::Shared::StartSessionsLocked(
    std::uint64_t mine, const std::weak_ptr<Shared>& weak,
    std::shared_ptr<const OpenObjects> objects) {
  auto manifest_records = std::make_shared<RecordChannel>(options.manifest_channel);
  auto kernel_records = std::make_shared<RecordChannel>(options.kernel_channel);
  {
    const std::scoped_lock view(view_mutex);
    manifest_channel = manifest_records;
    kernel_channel = kernel_records;
    open = std::move(objects);
  }
  Result<std::unique_ptr<etw::TraceSession>> manifest_session =
      backend->Start(ManifestSessionSpec(options));
  if (!manifest_session) {
    return std::unexpected(manifest_session.error());
  }
  manifest = *std::move(manifest_session);
  Result<std::unique_ptr<etw::TraceSession>> kernel_session =
      backend->Start(KernelSessionSpec(options));
  if (!kernel_session) {
    return std::unexpected(kernel_session.error());
  }
  kernel = *std::move(kernel_session);
  // Each of these runs on the consumer's thread.
  const auto on_consumer = [weak, mine](auto mark, Channel from) {
    return [weak, mine, mark, from](const auto&... error) {
      if (const std::shared_ptr<Shared> alive = weak.lock()) {
        (*alive.*mark)(mine, from, error...);
      }
    };
  };
  Result<std::shared_ptr<etw::TraceSource>> manifest_source =
      manifest->Open(std::make_shared<CaptureSink>(
          ManifestDecoders(), backend->Layouts(), manifest_records,
          on_consumer(&Shared::MarkAttached, Channel::kManifest), headers));
  if (!manifest_source) {
    return std::unexpected(manifest_source.error());
  }
  Result<std::shared_ptr<etw::TraceSource>> kernel_source =
      kernel->Open(std::make_shared<CaptureSink>(
          KernelDecoders(), Warned(backend->Layouts(), *log), kernel_records,
          on_consumer(&Shared::MarkAttached, Channel::kKernel)));
  if (!kernel_source) {
    return std::unexpected(kernel_source.error());
  }
  Result<etw::Consumer> manifest_drain =
      etw::Consumer::Start(*workers, L"manifest", *std::move(manifest_source),
                           on_consumer(&Shared::MarkEnded, Channel::kManifest),
                           on_consumer(&Shared::MarkCalling, Channel::kManifest));
  if (!manifest_drain) {
    return std::unexpected(manifest_drain.error());
  }
  manifest_consumer = *std::move(manifest_drain);
  Result<etw::Consumer> kernel_drain =
      etw::Consumer::Start(*workers, L"kernel", *std::move(kernel_source),
                           on_consumer(&Shared::MarkEnded, Channel::kKernel),
                           on_consumer(&Shared::MarkCalling, Channel::kKernel));
  if (!kernel_drain) {
    return std::unexpected(kernel_drain.error());
  }
  kernel_consumer = *std::move(kernel_drain);
  const Result<std::optional<Error>> enabled = manifest->EnableProviders();
  if (!enabled) {
    return std::unexpected(enabled.error());
  }
  if (*enabled && !std::exchange(stack_filter_warned, true)) {
    log->Write(LogLevel::kWarn, L"capture",
               L"Windows refused the stack filter, so every file and registry event has a stack: " +
                   (*enabled)->ToString());
  }
  EnableFilterEventsLocked();
  CaptureState expected = CaptureState::kStarting;
  if (!state.compare_exchange_strong(expected, CaptureState::kRunning)) {
    const std::scoped_lock view(view_mutex);
    return std::unexpected(
        ended.value_or(Error::Win32(kErrorCancelled, L"capture start: a consumer ended")));
  }
  return {};
}

void CaptureSessions::Shared::EnableFilterEventsLocked() {
  if (!options.filter_operations) {
    return;
  }
  if (!no_filter_events) {
    const Result<void> enabled = kernel->EnableFilterEvents();
    if (enabled) {
      const std::scoped_lock view(view_mutex);
      filter = {.on = true, .unavailable = {}};
      return;
    }
    no_filter_events = L"unavailable on this Windows build: " + enabled.error().ToString();
    log->Write(LogLevel::kWarn, L"capture",
               L"volume queries and device I/O control " + *no_filter_events);
  }
  const std::scoped_lock view(view_mutex);
  filter = {.on = false, .unavailable = *no_filter_events};
}

CaptureSessions::CaptureSessions(workers::Workers& workers, LogSink& log,
                                 std::unique_ptr<CaptureBackend> backend)
    : shared_(std::make_shared<Shared>(workers, log, std::move(backend))) {
  shared_->session_lock.StopAtShutdown(workers, L"capture sessions", shared_);
}

CaptureSessions::~CaptureSessions() { shared_->session_lock.StopAll(); }

Result<void> CaptureSessions::Start(const CaptureOptions& options, const std::stop_token& stop) {
  const std::shared_ptr<Shared> owner = shared_;
  Shared& shared = *owner;
  std::stop_source canceler;
  std::uint64_t mine = 0;
  {
    const std::unique_lock lock = shared.session_lock.Lock();
    const CaptureState now = shared.state.load();
    if (now == CaptureState::kStopping) {
      return std::unexpected(Error::Win32(kErrorBusy, L"capture start: a stop is in progress"));
    }
    if (now != CaptureState::kStopped) {
      return std::unexpected(Error::Win32(kErrorInvalidState, L"capture start: not stopped"));
    }
    mine = shared.BeginStartLocked(options, canceler);
  }
  // For an exception below.
  auto abandon = wil::scope_exit([&shared, mine]() noexcept { shared.AbandonStart(mine); });
  Result<std::shared_ptr<const OpenObjects>> open = [&] {
    const std::stop_callback forward(stop, [&canceler]() noexcept { canceler.request_stop(); });
    return ReadSnapshot(*shared.backend, canceler.get_token());
  }();
  if (open && (*open)->given_up != 0 && shared.log->Enabled(LogLevel::kInfo)) {
    shared.log->Write(
        LogLevel::kInfo, L"capture",
        std::format(L"open files: {} name queries given up after {} ms, "
                    L"{} more handles not queried",
                    (*open)->given_up, kOpenObjectNameWait.count(), (*open)->not_queried));
  }
  const std::unique_lock lock = shared.session_lock.Lock();
  if (!shared.StartIsCurrentLocked(mine)) {
    abandon.release();  // Whoever ended this start owns the state.
    return std::unexpected(Canceled());
  }
  Result<void> started;
  try {
    started = open ? shared.StartSessionsLocked(mine, owner, *std::move(open))
                   : Result<void>(std::unexpected(open.error()));
  } catch (...) {
    started = std::unexpected(
        Error::Win32(kErrorOutOfMemory, L"capture start: " + CurrentExceptionText()));
  }
  if (!started) {
    shared.CloseLocked(Shared::Report::kYes);
  }
  abandon.release();
  return started;
}

Result<void> CaptureSessions::CheckElevated() const { return ElevatedFor(*shared_->backend); }

bool CaptureSessions::Stop() {
  const std::shared_ptr<Shared> owner = shared_;
  const auto called = std::chrono::steady_clock::now();
  // Set by the first look that finds the capture running: a start can get there while this waits
  // for the lock.
  std::optional<Shared::AttachWait> wait;
  for (;;) {
    std::optional<Shared::Draining> draining;
    std::shared_ptr<Shared::StopRun> joined;
    {
      const std::unique_lock lock = owner->session_lock.Lock();
      const CaptureState now = owner->state.load();
      if (wait && wait->generation != owner->generation.load() && now != CaptureState::kStopping) {
        return owner->last_drained.load();  // Another stop ended that capture during the wait.
      }
      switch (now) {
        case CaptureState::kStopped:
          return owner->last_drained.load();
        case CaptureState::kStarting:
          // The start is in its snapshot, without the lock: it ends once it sees its generation
          // gone.
          owner->CloseLocked(Shared::Report::kNo);
          return owner->last_drained.load();
        case CaptureState::kStopping: {
          const std::scoped_lock view(owner->view_mutex);
          joined = owner->stop_run;
          break;
        }
        default:
          if (wait) {
            draining = owner->BeginStopLocked(called);
          } else {
            wait = owner->AttachWaitLocked(called);
          }
          break;
      }
    }
    if (joined) {
      return owner->WaitForStop(joined);
    }
    if (draining) {
      return owner->FinishStop(*std::move(draining));
    }
    owner->WaitForAttach(*wait);
  }
}

std::size_t CaptureSessions::waiting_stops() const {
  const std::scoped_lock lock(shared_->view_mutex);
  return shared_->waiting_stops;
}

CaptureState CaptureSessions::state() const noexcept { return shared_->state.load(); }

std::optional<Error> CaptureSessions::ended() const {
  const std::scoped_lock lock(shared_->view_mutex);
  return shared_->ended;
}

std::optional<Error> CaptureSessions::drain_error() const {
  const std::scoped_lock lock(shared_->view_mutex);
  return shared_->drain_error;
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

OpenKeys CaptureSessions::ReadOpenKeys(const std::stop_token& stop) {
  const std::shared_ptr<Shared> owner = shared_;
  OpenKeys open;
  try {
    open = owner->backend->ReadOpenKeys(stop);
  } catch (...) {
    open = {};
    open.incomplete = CurrentExceptionText();
  }
  if (!open.incomplete.empty() && !stop.stop_requested()) {
    owner->log->Write(
        LogLevel::kWarn, L"capture",
        L"open registry keys, rows of the others lack the start of the path: " + open.incomplete);
  }
  return open;
}

KeyBlockNames CaptureSessions::ReadKeyBlocks(const std::stop_token& stop) {
  const std::shared_ptr<Shared> owner = shared_;
  KeyBlockNames blocks;
  try {
    blocks = owner->key_rundown.Read(stop);
  } catch (...) {
    blocks = {.names = {}, .incomplete = CurrentExceptionText()};
  }
  if (!blocks.incomplete.empty() && !stop.stop_requested()) {
    owner->log->Write(LogLevel::kWarn, L"capture",
                      L"registry key rundown, rows of some keys lack the start of the path: " +
                          blocks.incomplete);
  }
  return blocks;
}

void CaptureSessions::ReleaseRecords() noexcept {
  // Before the lock: freed after it.
  std::shared_ptr<RecordChannel> manifest;
  std::shared_ptr<RecordChannel> kernel;
  std::shared_ptr<const OpenObjects> open;
  try {
    const std::scoped_lock lock(shared_->view_mutex);
    LossTexts texts = shared_->ChannelTexts();
    shared_->released_losses = shared_->ChannelLosses();
    shared_->released_texts = std::move(texts);
    manifest = std::exchange(shared_->manifest_channel, nullptr);
    kernel = std::exchange(shared_->kernel_channel, nullptr);
    open = std::exchange(shared_->open, nullptr);
  } catch (...) {
    return;  // Without memory for a text they stay until the next start.
  }
}

FilterRows CaptureSessions::filter_rows() const {
  const std::scoped_lock lock(shared_->view_mutex);
  return shared_->filter;
}

bool CaptureSessions::TryFlush() {
  const std::shared_ptr<Shared> owner = shared_;
  const std::unique_lock lock = owner->session_lock.TryLock();
  if (!lock.owns_lock() || !owner->manifest || !owner->kernel) {
    return false;
  }
  for (etw::TraceSession* session : {owner->manifest.get(), owner->kernel.get()}) {
    const Result<void> flushed = session->Flush();
    if (!flushed && !owner->flush_warned) {
      owner->flush_warned = true;
      owner->log->Write(LogLevel::kWarn, L"capture", L"flush: " + flushed.error().ToString());
    }
  }
  return true;
}

std::optional<LossCounts> CaptureSessions::TryPollLosses() {
  const std::shared_ptr<Shared> owner = shared_;
  const std::unique_lock lock = owner->session_lock.TryLock();
  return lock.owns_lock() ? std::optional<LossCounts>(owner->LossesLocked()) : std::nullopt;
}

LossCounts CaptureSessions::PollLosses() {
  const std::shared_ptr<Shared> owner = shared_;
  const std::unique_lock lock = owner->session_lock.Lock();
  return owner->LossesLocked();
}

}  // namespace qi::capture
