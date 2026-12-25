#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::etw {

// An opened trace a Consumer drains.
class TraceSource {
 public:
  TraceSource() = default;
  TraceSource(const TraceSource&) = delete;
  TraceSource& operator=(const TraceSource&) = delete;
  TraceSource(TraceSource&&) = delete;
  TraceSource& operator=(TraceSource&&) = delete;
  virtual ~TraceSource() = default;

  // Delivers events until Close or the end of the session. Called once.
  [[nodiscard]] virtual Result<void> Process() = 0;
  // Ends Process, or makes a Process not yet started return at once. Any thread; idempotent.
  virtual void Close() noexcept = 0;
};

// Real-time session `session_name` (OpenTraceW), its events delivered to `sink` on the thread in
// Process. The source holds `sink`. After Close it hands `sink` no further event, also none of
// those still queued: only a call already in `sink` finishes.
[[nodiscard]] Result<std::shared_ptr<TraceSource>> OpenRealTimeSource(
    const std::wstring& session_name, std::shared_ptr<native::EtwEventSink> sink);

// Runs once, on the consumer thread, when Process returns before Close: the session stopped, or
// the trace failed. Must not throw.
using ConsumerEnded = std::function<void(const Error& error)>;

// One session's consumer: TraceSource::Process on a Workers::Dedicated thread, qi-etw-<kind>
// (ProcessTrace takes one real-time session per call). Close, the destructor and Workers'
// shutdown step 2 (the thread's stop token) close the source, so Process returns; the destructor
// does not wait for the thread, which step 3 joins.
class Consumer {
 public:
  Consumer(const Consumer&) = delete;
  Consumer& operator=(const Consumer&) = delete;
  Consumer(Consumer&& other) noexcept = default;
  // Closes the source this consumer held.
  Consumer& operator=(Consumer&& other) noexcept;
  ~Consumer();

  // Starts the thread. Fails with ERROR_CANCELLED once Workers' shutdown has begun, and the source
  // is closed. `calling` runs on that thread right before Process; it must not throw.
  [[nodiscard]] static Result<Consumer> Start(workers::Workers& workers, std::wstring_view kind,
                                              std::shared_ptr<TraceSource> source,
                                              ConsumerEnded ended,
                                              std::function<void()> calling = {});

  // Closes the source; `ended` does not run after this, unless it is already running. Idempotent.
  void Close() noexcept;
  // Waits at most `bound` for the thread's task to return; true once it has, once Workers skipped
  // it (its thread first ran past shutdown step 2), or when this consumer holds no thread. Blocks:
  // call it from a worker, never from the thread itself.
  [[nodiscard]] bool WaitEnded(std::chrono::milliseconds bound) const;
  // Whether Process returned by itself: its session stopped, or it failed. False while the thread
  // runs, when a close (Close, the destructor or shutdown step 2) came first, which drops the
  // events still queued, and for a skipped task. True when this consumer holds no thread.
  [[nodiscard]] bool Drained() const noexcept;
  // The error Process returned, when it ended by itself other than by its session's stop: the
  // events after it are missing. Read it once WaitEnded returned true. Any thread.
  [[nodiscard]] std::optional<Error> Failure() const;

 private:
  struct State;
  explicit Consumer(std::shared_ptr<State> state) noexcept;

  std::shared_ptr<State> state_;
};

}  // namespace qi::etw
