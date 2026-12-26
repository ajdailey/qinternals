#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>

#include "qi/capture/capture_specs.h"
#include "qi/capture/losses.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/record_channel.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/consumer.h"
#include "qi/etw/schema_cache.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/native/etw_calls.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::capture {

// Where the capture's sessions, open objects and event layouts come from. Elevated and
// ReadOpenObjects can run on two threads at once, and beside a session call: a start that was
// canceled may still be in its snapshot when the next one begins.
class CaptureBackend : public etw::SessionBackend {
 public:
  [[nodiscard]] virtual OpenObjects ReadOpenObjects(const std::stop_token& stop) = 0;
  // native::QueryEventLayout outside tests.
  [[nodiscard]] virtual etw::LayoutLookup Layouts() = 0;
};

// etw sessions of this process, `open_objects` for the open-handle snapshot.
[[nodiscard]] std::unique_ptr<CaptureBackend> MakeSystemCaptureBackend(
    std::unique_ptr<OpenObjectSource> open_objects);

enum class CaptureState : std::uint8_t {
  kStopped,
  kStarting,
  kRunning,
  kEnded,     // A consumer ended while starting or running; Stop clears it.
  kStopping,  // Stop waits for the consumers.
};

// The capture's sessions and their consumers. Start: enter kStarting; without the session lock,
// probe (elevation) and take the open-handle snapshot; under the lock, start both sessions, both
// consumers (qi-etw-manifest, qi-etw-kernel), then the manifest providers. Stop: under the lock,
// stop both sessions (each consumer receives its last buffers) and enter kStopping; without it,
// wait for both consumers under one 5 s deadline; under it, close both traces, report the losses
// and enter kStopped. The lock (etw::SessionLock) is held across the session calls only. Shutdown
// step 4 and the destructor wait 1 s for it, then stop both sessions by name and log one WARN; with
// the lock they stop both sessions and close both traces at once, without the consumer wait or a
// loss report. A consumer that ends while starting or running moves the state to kEnded at once,
// and never back; an end after a stop began, or of an earlier capture, is not kept. Thread-safe.
class CaptureSessions {
 public:
  CaptureSessions(workers::Workers& workers, LogSink& log, std::unique_ptr<CaptureBackend> backend);
  CaptureSessions(const CaptureSessions&) = delete;
  CaptureSessions& operator=(const CaptureSessions&) = delete;
  CaptureSessions(CaptureSessions&&) = delete;
  CaptureSessions& operator=(CaptureSessions&&) = delete;
  // Stops a running capture as shutdown step 4 does; blocks up to 1 s for a session call: destroy
  // it on a worker, or after Workers' shutdown. During a Stop's consumer wait it stops both
  // sessions by name; that Stop holds the state and closes its traces at its deadline.
  ~CaptureSessions();

  // Fails at once with ERROR_BUSY while a Stop waits for the consumers. Otherwise fails with
  // ERROR_INVALID_STATE unless stopped, ERROR_ACCESS_DENIED unelevated, ERROR_CANCELLED when
  // `stop`, a Stop, the shutdown or the destructor comes during the open-handle snapshot, or the
  // first failed call; a failed start leaves nothing running. Blocks: call it from a worker.
  [[nodiscard]] Result<void> Start(const CaptureOptions& options, const std::stop_token& stop);
  // True when both consumers of the last capture had drained before its traces were closed, or none
  // ran: each channel holds every record delivered, and its TrailingGap is final. False when one
  // was still running at the deadline, or when a failed start, the shutdown (step 2 closes both
  // traces) or the destructor closed its trace first: the last buffers were discarded. A trace that
  // failed also reads as drained: check ended() too, which holds a failure from before the stop
  // began; nothing reports a later one. A Stop of a stopped capture returns that same result. A
  // Stop during a start's snapshot cancels the start and returns at once. A Stop during another's
  // consumer wait runs no second sequence: it waits for the first and returns its result (false
  // past the first one's deadline plus 1 s). Blocks: call it from a worker.
  [[nodiscard]] bool Stop();

  // Stops waiting for another Stop's result.
  [[nodiscard]] std::size_t waiting_stops() const;

  [[nodiscard]] CaptureState state() const noexcept;
  // The error the first consumer to end reported, since the last Start.
  [[nodiscard]] std::optional<Error> ended() const;
  // The last start's channels, which the merge drains, and open objects; null until its snapshot is
  // taken.
  [[nodiscard]] std::shared_ptr<RecordChannel> manifest_channel() const;
  [[nodiscard]] std::shared_ptr<RecordChannel> kernel_channel() const;
  [[nodiscard]] std::shared_ptr<const OpenObjects> open_objects() const;
  // Both channels' counts and the sessions' losses; logs each reason's first WARN. The sessions'
  // losses are queried while they run, and after a stop are those it returned, until the next
  // start. Call it from a worker.
  [[nodiscard]] LossCounts PollLosses();

 private:
  struct Shared;

  std::shared_ptr<Shared> shared_;
};

}  // namespace qi::capture
