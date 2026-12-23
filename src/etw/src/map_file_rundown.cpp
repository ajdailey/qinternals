#include "qi/etw/map_file_rundown.h"

#include <wil/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/etw/session_lock.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

constexpr std::wstring_view kComponent = L"etw";
constexpr std::wstring_view kRundownKind = L"rundown";
constexpr std::uint32_t kErrorAccessDenied = 5;  // ERROR_ACCESS_DENIED
constexpr std::uint32_t kErrorOutOfMemory = 14;  // ERROR_OUTOFMEMORY: an exception's stand-in.
constexpr std::uint32_t kErrorOperationAborted = 995;  // ERROR_OPERATION_ABORTED
constexpr std::uint32_t kErrorCancelled = 1223;        // ERROR_CANCELLED
constexpr std::uint32_t kErrorTimeout = 1460;          // ERROR_TIMEOUT
constexpr std::uint32_t kRundownBufferKib = 256;
constexpr std::uint32_t kRundownMinimumBuffers = 64;
constexpr std::uint32_t kRundownMaximumBuffers = 256;
constexpr std::chrono::seconds kDrainBound{10};
constexpr std::chrono::milliseconds kStopPoll{100};

// The collector, fed on the consumer thread; read once the thread has ended.
class CollectingSink final : public native::EtwEventSink {
 public:
  void OnEvent(const native::EtwEvent& event) noexcept override {
    delivering_.store(true);
    try {
      collector_.Add(event);
    } catch (const std::exception&) {
      failed_ = true;  // Out of memory: the views read so far stand, the rundown fails.
    }
  }

  // An event has arrived: ProcessTrace is delivering. Any thread.
  [[nodiscard]] bool delivering() const noexcept { return delivering_.load(); }
  // Read once the consumer thread has ended.
  [[nodiscard]] const RundownCollector& collector() const noexcept { return collector_; }
  [[nodiscard]] bool failed() const noexcept { return failed_; }

  // The consumer's end, on its thread: keeps the first error.
  void Ended(const Error& error) noexcept {
    try {
      const std::scoped_lock lock(mutex_);
      if (!ended_) {
        ended_ = error;
      }
    } catch (...) {
      return;  // Out of memory copying the text: the end reads as canceled.
    }
  }
  [[nodiscard]] std::optional<Error> ended() {
    const std::scoped_lock lock(mutex_);
    return ended_;
  }

 private:
  std::atomic<bool> delivering_{false};
  RundownCollector collector_;
  bool failed_ = false;
  std::mutex mutex_;  // Guards ended_; held for no call.
  std::optional<Error> ended_;
};

// The rundown's session, set under its SessionLock, which is held across the session calls only:
// the waits for the first event and for the drain run without it.
struct RundownSessions {
  RundownSessions(workers::Workers& pool, LogSink& sink, std::unique_ptr<SessionBackend> sessions)
      : workers(&pool),
        log(&sink),
        backend(std::move(sessions)),
        session_lock(sink, std::wstring(kComponent), L"map-file rundown",
                     {.locked = [this] { static_cast<void>(StopLocked()); },
                      .by_name = [this] { return backend->StopByName(MapFileRundownSession()); }}) {
  }

  // The session's final losses; nullopt when its stop did not return them, or none runs. Under
  // session_lock.
  std::optional<native::EtwLosses> StopLocked() noexcept {
    const std::unique_ptr<TraceSession> stopping = std::move(session);
    if (!stopping) {
      return std::nullopt;
    }
    return StopSession(*stopping, kRundownKind, *log, kComponent);
  }
  std::optional<native::EtwLosses> Stop() {
    const std::unique_lock lock = session_lock.Lock();
    return StopLocked();
  }
  // Stop for a scope's end; a lock that fails leaves the session to shutdown step 4.
  void StopIfPossible() noexcept {
    try {
      static_cast<void>(Stop());
    } catch (...) {
      return;
    }
  }

  workers::Workers* workers;
  LogSink* log;
  std::unique_ptr<SessionBackend> backend;
  std::unique_ptr<TraceSession> session;
  SessionLock session_lock;
};

// Polls `done` until it is true, `stop` is requested or kDrainBound passes.
template <typename Done>
[[nodiscard]] Result<void> WaitFor(const Done& done, const std::stop_token& stop,
                                   std::wstring_view what) {
  const auto deadline = std::chrono::steady_clock::now() + kDrainBound;
  while (!done()) {
    if (stop.stop_requested()) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"map-file rundown canceled"));
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return std::unexpected(
          Error::Win32(kErrorTimeout, std::format(L"map-file rundown: {} within 10 s", what)));
    }
  }
  return {};
}

[[nodiscard]] std::chrono::milliseconds Between(std::chrono::steady_clock::time_point from,
                                                std::chrono::steady_clock::time_point to) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(to - from);
}

}  // namespace

SessionSpec MapFileRundownSession() {
  return {.kind = std::wstring(kRundownKind),
          .mode = native::EtwLoggerMode::kSystemLogger,
          .providers = {},
          .classic_flags = classic_flag::kImageLoad | classic_flag::kVaMap |
                           classic_flag::kFileIoInit | classic_flag::kFileIo |
                           classic_flag::kDiskFileIo | classic_flag::kDiskIo,
          .buffer_kib = kRundownBufferKib,
          .minimum_buffers = kRundownMinimumBuffers,
          .maximum_buffers = kRundownMaximumBuffers,
          .flush_timer = std::chrono::seconds{1},
          .stacks = false};
}

bool RundownCounts::Complete() const {
  return losses && losses->events_lost == 0 && losses->real_time_buffers_lost == 0 &&
         lost_notices == 0 && decode_failures == 0 &&
         FileIoEvents(file_io::kMapFileRundownStart) != 0 && image_starts != 0;
}

std::wstring ToText(const RundownCounts& counts) {
  std::wstring text = std::format(
      L"{} map events, {} image start events, name events {} (0), {} (32), {} (36), views named {} "
      L"by name events and {} by image events, {} views without an end event, file keys: {} with "
      L"two "
      L"image names, {} with another image name than their name event's, {} of {} without a name, "
      L"{} events not decoded, {} loss events, ",
      counts.FileIoEvents(file_io::kMapFileRundownStart), counts.image_starts,
      counts.FileIoEvents(file_io::kName), counts.FileIoEvents(file_io::kFileCreate),
      counts.FileIoEvents(file_io::kFileRundown), counts.views_named_by_event,
      counts.views_named_by_image, counts.views_without_end, counts.keys_with_two_images,
      counts.keys_image_not_event, counts.keys_without_name, counts.view_keys,
      counts.decode_failures, counts.lost_notices);
  text += counts.losses ? std::format(L"{} events and {} buffers lost", counts.losses->events_lost,
                                      counts.losses->real_time_buffers_lost)
                        : std::wstring(L"events and buffers lost unknown");
  text += std::format(L", start to stop {} ms, stop to drained {} ms", counts.start_to_stop.count(),
                      counts.stop_to_drained.count());
  if (counts.first_failure) {
    text += L"; first not decoded: " + counts.first_failure->ToString();
  }
  return text;
}

namespace {

[[nodiscard]] Result<RundownViews> RunRundown(RundownSessions& sessions,
                                              const std::stop_token& stop) {
  if (!sessions.backend->Elevated()) {
    return std::unexpected(
        Error::Win32(kErrorAccessDenied, L"map-file rundown: administrator rights needed"));
  }
  const SessionSpec spec = MapFileRundownSession();
  auto sink = std::make_shared<CollectingSink>();
  // For an exception below: a failed thread start leaves no session running.
  auto abandon = wil::scope_exit([&sessions]() noexcept { sessions.StopIfPossible(); });
  std::shared_ptr<TraceSource> source;
  {
    const std::unique_lock lock = sessions.session_lock.Lock();
    Result<std::unique_ptr<TraceSession>> started = sessions.backend->Start(spec);
    if (!started) {
      return std::unexpected(started.error());
    }
    sessions.session = *std::move(started);
    Result<std::shared_ptr<TraceSource>> opened = sessions.session->Open(sink);
    if (!opened) {
      static_cast<void>(sessions.StopLocked());
      return std::unexpected(opened.error());
    }
    source = *std::move(opened);
  }
  const auto session_started = std::chrono::steady_clock::now();
  // The session's stop ends ProcessTrace once the last buffer is delivered: that end is expected.
  Result<Consumer> consumer = Consumer::Start(*sessions.workers, spec.kind, std::move(source),
                                              [sink](const Error& error) { sink->Ended(error); });
  if (!consumer) {
    static_cast<void>(sessions.Stop());
    return std::unexpected(consumer.error());
  }
  // A session stopped before ProcessTrace runs is assumed (not measured) to deliver nothing.
  const Result<void> started =
      WaitFor([&sink, &consumer] { return sink->delivering() || consumer->WaitEnded(kStopPoll); },
              stop, L"no event arrived");
  if (!started || !sink->delivering()) {
    static_cast<void>(sessions.Stop());
    consumer->Close();
    if (!started) {
      return std::unexpected(started.error());
    }
    // Only a close ends the consumer without `ended`: the stop of shutdown step 2.
    return std::unexpected(
        sink->ended().value_or(Error::Win32(kErrorCancelled, L"map-file rundown canceled")));
  }
  const auto stopping = std::chrono::steady_clock::now();
  const std::optional<native::EtwLosses> losses = sessions.Stop();
  abandon.release();
  const Result<void> drained = WaitFor([&consumer] { return consumer->WaitEnded(kStopPoll); }, stop,
                                       L"the consumer did not drain");
  if (!drained) {
    consumer->Close();
    return std::unexpected(drained.error());
  }
  if (sink->failed()) {
    return std::unexpected(Error::Win32(kErrorOutOfMemory, L"map-file rundown: out of memory"));
  }
  // The stop ends ProcessTrace with ERROR_OPERATION_ABORTED; any other end lost the views after it.
  // No end at all is a trace closed during the drain: shutdown step 2.
  const Error ended = sink->ended().value_or(
      Error::Win32(kErrorCancelled, L"map-file rundown canceled: the trace was closed"));
  if (ended.code() != kErrorOperationAborted) {
    return std::unexpected(ended);
  }
  RundownViews result{.views = sink->collector().Views(), .counts = sink->collector().Counts()};
  result.counts.losses = losses;
  result.counts.start_to_stop = Between(session_started, stopping);
  result.counts.stop_to_drained = Between(stopping, std::chrono::steady_clock::now());
  if (!result.counts.Complete()) {
    sessions.log->Write(LogLevel::kWarn, kComponent,
                        L"map-file rundown incomplete: " + ToText(result.counts));
  }
  return result;
}

}  // namespace

MapFileRundown::Run MakeMapFileRundownRun(workers::Workers& workers, LogSink& log,
                                          std::unique_ptr<SessionBackend> backend) {
  auto sessions = std::make_shared<RundownSessions>(workers, log, std::move(backend));
  sessions->session_lock.StopAtShutdown(workers, L"map-file rundown", sessions);
  return [sessions](const std::stop_token& stop) { return RunRundown(*sessions, stop); };
}

MapFileRundown::MapFileRundown(Run run, Clock now) : run_(std::move(run)), now_(std::move(now)) {
  if (!now_) {
    now_ = [] { return std::chrono::steady_clock::now(); };
  }
}

std::size_t MapFileRundown::waiting() {
  const std::scoped_lock lock(mutex_);
  return waiting_;
}

Result<RundownViews> MapFileRundown::Views(const std::stop_token& stop,
                                           std::chrono::milliseconds reuse) {
  std::unique_lock lock(mutex_);
  if (kept_) {
    const auto age = now_() - kept_->ended;
    if (age >= kMaxRundownReuse) {
      kept_.reset();
    } else if (age < std::min<std::chrono::steady_clock::duration>(reuse, kMaxRundownReuse)) {
      return *kept_->result;
    }
  }
  if (running_) {
    const std::shared_ptr<Pending> shared = running_;
    ++waiting_;
    const bool done = changed_.wait(lock, stop, [&shared] { return shared->result != nullptr; });
    --waiting_;
    if (!done) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"map-file rundown canceled"));
    }
    return *shared->result;
  }
  const auto mine = std::make_shared<Pending>();
  // Made before the run, so a run that ends out of memory still has a result to share.
  Outcome outcome{.result = std::make_shared<const Result<RundownViews>>(
                      std::unexpected(Error::Win32(kErrorOutOfMemory, L"map-file rundown"))),
                  .ended = {}};
  running_ = mine;
  lock.unlock();
  RunInto(outcome, stop);
  // From here to the notify nothing allocates: every waiting caller gets a result.
  lock.lock();
  mine->result = outcome.result;
  running_.reset();
  if (*outcome.result && (*outcome.result)->counts.Complete()) {
    kept_ = outcome;
  }
  lock.unlock();
  changed_.notify_all();
  return *outcome.result;
}

void MapFileRundown::RunInto(Outcome& outcome, const std::stop_token& stop) noexcept {
  try {
    try {
      const auto result = std::make_shared<const Result<RundownViews>>(run_(stop));
      outcome = Outcome{.result = result, .ended = now_()};
    } catch (const std::exception&) {
      outcome.result = std::make_shared<const Result<RundownViews>>(std::unexpected(
          Error::Win32(kErrorOutOfMemory, L"map-file rundown: " + CurrentExceptionText())));
    }
  } catch (...) {
    return;  // Out of memory in the text: the outcome keeps the failure it came with.
  }
}

}  // namespace qi::etw
