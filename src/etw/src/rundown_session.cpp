#include "qi/etw/rundown_session.h"

#include <wil/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/etw/session_lock.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

using std::chrono::milliseconds;
using std::chrono::steady_clock;

constexpr std::wstring_view kComponent = L"etw";
constexpr std::uint32_t kErrorOutOfMemory = 14;  // ERROR_OUTOFMEMORY: an exception's stand-in.
constexpr std::uint32_t kErrorOperationAborted = 995;  // ERROR_OPERATION_ABORTED
constexpr std::uint32_t kErrorCancelled = 1223;        // ERROR_CANCELLED
constexpr std::uint32_t kErrorTimeout = 1460;          // ERROR_TIMEOUT
constexpr milliseconds kStopPoll{100};

// Hands the events on, on the consumer's thread, and tells how far that thread is.
class HandingSink final : public native::EtwEventSink {
 public:
  explicit HandingSink(std::function<void(const native::EtwEvent&)> on_event)
      : on_event_(std::move(on_event)) {}

  void OnEvent(const native::EtwEvent& event) noexcept override {
    try {
      if (!delivering_.exchange(true)) {
        const std::scoped_lock lock(mutex_);
        changed_.notify_all();
      }
      on_event_(event);
    } catch (const std::exception&) {
      failed_ = true;  // Out of memory.
    }
  }

  // The consumer's thread is about to call ProcessTrace.
  void Calling() noexcept {
    {
      const std::scoped_lock lock(mutex_);
      calling_ = true;
    }
    changed_.notify_all();
  }
  // Whether it is, after at most `bound`.
  [[nodiscard]] bool WaitCalling(milliseconds bound) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, bound, [this] { return calling_; });
  }
  // Whether an event has arrived, after at most `bound`.
  [[nodiscard]] bool WaitDelivering(milliseconds bound) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, bound, [this] { return delivering_.load(); });
  }
  // Read once the consumer's thread has ended.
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
  std::function<void(const native::EtwEvent&)> on_event_;
  std::atomic<bool> delivering_{false};
  bool failed_ = false;
  std::mutex mutex_;  // Guards calling_ and ended_; held for no call.
  std::condition_variable changed_;
  bool calling_ = false;
  std::optional<Error> ended_;
};

[[nodiscard]] milliseconds Between(steady_clock::time_point from, steady_clock::time_point to) {
  return std::chrono::duration_cast<milliseconds>(to - from);
}

}  // namespace

// The session, set under its SessionLock, which is held across the session calls only.
struct RundownSession::Shared {
  Shared(workers::Workers& pool, LogSink& sink, std::shared_ptr<SessionBackend> sessions,
         Options with)
      : workers(&pool),
        log(&sink),
        backend(std::move(sessions)),
        options(std::move(with)),
        session_lock(sink, std::wstring(kComponent), options.what,
                     {.locked = [this] { static_cast<void>(StopLocked()); },
                      .by_name = [this] { return backend->StopByName(options.spec); }}) {}

  // The session's final losses; nullopt when its stop did not return them, or none runs. Under
  // session_lock.
  std::optional<native::EtwLosses> StopLocked() noexcept {
    const std::unique_ptr<TraceSession> stopping = std::move(session);
    if (!stopping) {
      return std::nullopt;
    }
    return StopSession(*stopping, options.spec.kind, *log, kComponent);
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

  // Starts the session and opens its trace.
  [[nodiscard]] Result<std::shared_ptr<TraceSource>> Open(
      const std::shared_ptr<HandingSink>& sink) {
    const std::unique_lock lock = session_lock.Lock();
    Result<std::unique_ptr<TraceSession>> started = backend->Start(options.spec);
    if (!started) {
      return std::unexpected(started.error());
    }
    session = *std::move(started);
    return session->Open(sink);
  }

  [[nodiscard]] Error Failed(std::uint32_t code, std::wstring_view why) const {
    return Error::Win32(code, std::format(L"{}{}", options.what, why));
  }
  // Polls `done`, which waits for its argument at most, until it is true, `stop` is requested or
  // `bound` passes; false for the bound.
  template <typename Done>
  [[nodiscard]] Result<bool> WaitFor(const Done& done, milliseconds bound,
                                     const std::stop_token& stop) const {
    const auto deadline = steady_clock::now() + bound;
    for (;;) {
      const auto left = std::chrono::ceil<milliseconds>(deadline - steady_clock::now());
      if (done(std::clamp(left, milliseconds{0}, kStopPoll))) {
        return true;
      }
      if (stop.stop_requested()) {
        return std::unexpected(Failed(kErrorCancelled, L" canceled"));
      }
      if (steady_clock::now() >= deadline) {
        return false;
      }
    }
  }

  workers::Workers* workers;
  LogSink* log;
  std::shared_ptr<SessionBackend> backend;
  Options options;
  std::unique_ptr<TraceSession> session;
  SessionLock session_lock;
};

RundownSession::RundownSession(workers::Workers& workers, LogSink& log,
                               std::shared_ptr<SessionBackend> backend, Options options)
    : shared_(std::make_shared<Shared>(workers, log, std::move(backend), std::move(options))) {
  shared_->session_lock.StopAtShutdown(workers, shared_->options.what, shared_);
}

Result<RundownSession::End> RundownSession::Run(
    std::function<void(const native::EtwEvent&)> on_event, const std::stop_token& stop) {
  const std::shared_ptr<Shared> shared = shared_;
  const Options& options = shared->options;
  const auto sink = std::make_shared<HandingSink>(std::move(on_event));
  // For an exception and every early return below.
  auto abandon = wil::scope_exit([&shared]() noexcept { shared->StopIfPossible(); });
  Result<std::shared_ptr<TraceSource>> source = shared->Open(sink);
  if (!source) {
    return std::unexpected(source.error());
  }
  const auto session_started = steady_clock::now();
  // The session's stop ends ProcessTrace once the last buffer is delivered: that end is expected.
  // The consumer closes its trace when it goes.
  const Result<Consumer> consumer = Consumer::Start(
      *shared->workers, options.spec.kind, *std::move(source),
      [sink](const Error& error) { sink->Ended(error); }, [sink]() noexcept { sink->Calling(); });
  if (!consumer) {
    return std::unexpected(consumer.error());
  }
  // Whether the thread is done, which ends each wait below.
  bool ended = false;
  const auto thread_ended = [&] {
    ended = consumer->WaitEnded(milliseconds{0});
    return ended;
  };
  const Result<bool> called =
      shared->WaitFor([&](milliseconds most) { return thread_ended() || sink->WaitCalling(most); },
                      options.call_bound, stop);
  if (!called) {
    return std::unexpected(called.error());
  }
  if (!*called) {
    return std::unexpected(shared->Failed(kErrorTimeout, L": its thread did not run in time"));
  }
  const Result<bool> attached = shared->WaitFor(
      [&](milliseconds most) { return thread_ended() || sink->WaitDelivering(most); },
      options.attach_bound, stop);
  if (!attached) {
    return std::unexpected(attached.error());
  }
  if (ended && !sink->WaitDelivering(milliseconds{0})) {
    // Only a close ends the consumer without `ended`: the stop of shutdown step 2.
    return std::unexpected(sink->ended().value_or(shared->Failed(kErrorCancelled, L" canceled")));
  }
  if (!*attached && options.needs_event) {
    return std::unexpected(shared->Failed(kErrorTimeout, L": no event arrived in time"));
  }
  const auto stopping = steady_clock::now();
  End end;
  end.losses = shared->Stop();
  abandon.release();
  const Result<bool> drained =
      shared->WaitFor([&consumer](milliseconds most) { return consumer->WaitEnded(most); },
                      options.drain_bound, stop);
  if (!drained) {
    return std::unexpected(drained.error());
  }
  if (!*drained) {
    return std::unexpected(shared->Failed(kErrorTimeout, L": the consumer did not drain in time"));
  }
  if (sink->failed()) {
    return std::unexpected(shared->Failed(kErrorOutOfMemory, L": out of memory"));
  }
  // The stop ends ProcessTrace with ERROR_OPERATION_ABORTED; any other end lost the events after
  // it. No end at all is a trace closed during the drain: shutdown step 2.
  const Error reason =
      sink->ended().value_or(shared->Failed(kErrorCancelled, L" canceled: the trace was closed"));
  if (reason.code() != kErrorOperationAborted) {
    return std::unexpected(reason);
  }
  end.start_to_stop = Between(session_started, stopping);
  end.stop_to_drained = Between(stopping, steady_clock::now());
  return end;
}

}  // namespace qi::etw
