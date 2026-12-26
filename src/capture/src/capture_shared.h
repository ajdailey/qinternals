#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>

#include "key_rundown.h"
#include "qi/capture/capture_sessions.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/event.h"
#include "qi/capture/header_processes.h"
#include "qi/capture/losses.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/record_channel.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/etw/session_lock.h"
#include "qi/native/etw_owners.h"

namespace qi::capture {

// The state a CaptureSessions shares with its consumers' threads and shutdown step 4. The start is
// in capture_sessions.cpp; the stop sequence, a consumer's end and the losses in capture_stop.cpp.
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

  // How far a consumer is into ProcessTrace.
  struct Attaching {
    std::optional<std::chrono::steady_clock::time_point> called;
    bool done = false;
  };

  // A stop's wait for the consumers of generation `generation` to attach: `begun` when it found the
  // capture running, `limit` at most.
  struct AttachWait {
    std::uint64_t generation = 0;
    std::chrono::steady_clock::time_point begun;
    std::chrono::steady_clock::time_point limit;
    std::chrono::milliseconds bound{};
  };

  enum class Report : std::uint8_t { kYes, kNo };

  Shared(workers::Workers& pool, LogSink& sink, std::unique_ptr<CaptureBackend> capture_backend);

  // Leaves kStopped for kStarting: a new generation, with nothing of the last capture kept. Under
  // session_lock.
  [[nodiscard]] std::uint64_t BeginStartLocked(const CaptureOptions& with,
                                               const std::stop_source& canceler);
  // Whether the start of generation `mine` still owns the state: no Stop, shutdown or later Start
  // came. Under session_lock.
  [[nodiscard]] bool StartIsCurrentLocked(std::uint64_t mine) const noexcept;

  // Closes what the start of generation `mine` left, while it still owns the state: a start that
  // ends by an exception leaves no kStarting behind. Takes session_lock.
  void AbandonStart(std::uint64_t mine) noexcept;

  // The start's sessions, consumers and providers, then kRunning; a failure leaves what started for
  // CloseLocked. Under session_lock.
  [[nodiscard]] Result<void> StartSessionsLocked(std::uint64_t mine,
                                                 const std::weak_ptr<Shared>& weak,
                                                 std::shared_ptr<const OpenObjects> objects);

  // Adds the filter events to the kernel session when the options ask for them. A failure leaves
  // the capture without them. Under session_lock.
  void EnableFilterEventsLocked();

  // The end of a consumer of generation `mine`, on its thread: the state leaves kStarting or
  // kRunning for kEnded. An end after a stop began, or of an earlier capture, changes nothing.
  void MarkEnded(std::uint64_t mine, Channel from, const Error& error) noexcept;

  // The consumer of `from`, of generation `mine`, is about to call ProcessTrace, on its thread.
  void MarkCalling(std::uint64_t mine, Channel from) noexcept;
  // It has had its first event, or has ended: a stop loses none of it to the attaching.
  void MarkAttached(std::uint64_t mine, Channel from) noexcept;
  // The wait of a stop, called at `called`, that finds the capture running now: at most half the
  // stop bound. Under session_lock.
  [[nodiscard]] AttachWait AttachWaitLocked(std::chrono::steady_clock::time_point called) const;
  // Waits until each consumer of that generation has had an event, has ended, or called
  // ProcessTrace `bound` ago; one that has not called it counts from `begun`. Without session_lock.
  void WaitForAttach(const AttachWait& wait);

  // Ends the generation, cancels a start's snapshot, stops both sessions and keeps their final
  // losses. Under session_lock.
  void StopSessionsLocked() noexcept;
  // Stops both sessions and closes both traces at once, without the consumer wait: a failed or
  // canceled start, shutdown step 4 and the destructor. Under session_lock.
  void CloseLocked(Report report) noexcept;
  void KeepDrainError(std::optional<Error> error) noexcept;
  // Shutdown step 4 and the destructor, under session_lock. During a Stop's consumer wait the
  // sessions are stopped already; they are stopped by name again, and that Stop closes its traces.
  void ShutdownStopLocked() noexcept;
  // The first part of a Stop that began at `begun`, under session_lock: both sessions stopped,
  // state kStopping.
  [[nodiscard]] Draining BeginStopLocked(std::chrono::steady_clock::time_point begun);
  // The rest of a Stop: waits for both consumers under the run's deadline without session_lock,
  // then closes both traces, reports the losses and enters kStopped under it. True when both
  // drained. Every failure inside reads as not drained, so kStopping always ends.
  [[nodiscard]] bool FinishStop(Draining draining) noexcept;
  // A second Stop: the first one's result, or false when it has none by the first one's deadline
  // plus etw::kStopLockBound.
  [[nodiscard]] bool WaitForStop(const std::shared_ptr<StopRun>& run);
  // Both sessions by name, with or without session_lock: only each spec's kind is read.
  [[nodiscard]] Result<void> StopByName();

  // What both channels have lost, released ones included, and their first errors. Under view_mutex.
  [[nodiscard]] LossCounts ChannelLosses() const noexcept;
  [[nodiscard]] LossTexts ChannelTexts() const;
  // Both channels' counts and the sessions' losses, reported to `warnings`. Under session_lock.
  [[nodiscard]] LossCounts LossesLocked();
  void ReportLossesLocked() noexcept;
  // Logs `headers` at INFO, once a capture. Under session_lock.
  void ReportHeadersLocked() noexcept;

  workers::Workers* workers;
  LogSink* log;
  // Its session calls run under session_lock; Elevated and ReadOpenObjects without it.
  std::shared_ptr<CaptureBackend> backend;
  std::shared_ptr<HeaderProcesses> headers;  // Of the manifest session. Under session_lock.
  detail::KeyRundown key_rundown;            // Has its own lock.
  std::atomic<CaptureState> state{CaptureState::kStopped};
  // Advanced by each start and each stop, so a consumer's end and a start that ran its snapshot
  // without the lock can tell whether their capture is still the current one.
  std::atomic<std::uint64_t> generation{0};
  // Whether the last capture's consumers had both drained when its traces were closed.
  std::atomic<bool> last_drained{true};

  // Under session_lock: held across the session calls of Start, Stop and PollLosses, never across
  // the open-handle snapshot or the consumer wait.
  CaptureOptions options{};
  std::stop_source start_canceler{std::nostopstate};  // Ends the current start's snapshot.
  std::unique_ptr<etw::TraceSession> manifest;
  std::unique_ptr<etw::TraceSession> kernel;
  // Each session's losses, from the last query or its stop; kept until the next start.
  native::EtwLosses manifest_losses{};
  native::EtwLosses kernel_losses{};
  std::optional<etw::Consumer> manifest_consumer;
  std::optional<etw::Consumer> kernel_consumer;
  LossWarnings warnings;
  bool flush_warned = false;
  // Why this Windows build does not offer the filter events: found once, by the first start that
  // asks for them.
  std::optional<std::wstring> no_filter_events;
  bool stack_filter_warned = false;  // Logged once.
  etw::SessionLock session_lock;

  // Guards what other threads read; held for no call.
  mutable std::mutex view_mutex;
  std::condition_variable stop_done;  // stop_run's result set.
  std::condition_variable attached;   // `attaching` changed.
  std::array<Attaching, kChannels> attaching{};
  std::shared_ptr<StopRun> stop_run;  // The last stop sequence.
  std::size_t waiting_stops = 0;      // Callers in WaitForStop, and waiting in WaitForAttach.
  FilterRows filter;
  std::optional<Error> ended;
  std::optional<Error> drain_error;  // Why a consumer's trace failed, as its stop found it.
  std::shared_ptr<RecordChannel> manifest_channel;
  std::shared_ptr<RecordChannel> kernel_channel;
  std::shared_ptr<const OpenObjects> open;
  // What the channels that ReleaseRecords let go of had lost.
  LossCounts released_losses;
  LossTexts released_texts;
};

}  // namespace qi::capture
