#pragma once

#include <atomic>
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

// Where the capture's sessions, open objects and event layouts come from.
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

// The capture's sessions and their consumers. Start: probe (elevation), open-handle snapshot,
// both sessions, both consumers (qi-etw-manifest, qi-etw-kernel), then the manifest providers.
// Stop: under an etw::SessionLock, query the losses, stop both sessions (each consumer receives
// its last buffers) and enter kStopping; without the lock, wait for both consumers under one 5 s
// deadline; under the lock, close both traces and enter kStopped. The lock is held across the
// session calls only. Shutdown step 4 and the destructor wait 1 s for it, then stop both sessions
// by name and log one WARN; with the lock they stop both sessions and close both traces at once,
// without the consumer wait or a loss report. A consumer that ends while starting or running
// moves the state to kEnded at once, and never back; an end after a stop began is expected and
// not kept. Thread-safe.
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
  // `stop` comes during the open-handle snapshot, or the first failed call; a failed start leaves
  // nothing running. Blocks: call it from a worker.
  [[nodiscard]] Result<void> Start(const CaptureOptions& options, const std::stop_token& stop);
  // True when both consumers ended (or none ran): each channel's producer is done, and its
  // TrailingGap is final. False when one outlived the deadline: its trace was closed, and its
  // channel's trailing gap is unknown. A Stop during another's consumer wait runs no second
  // sequence: it waits for the first and returns its result (false past the first one's deadline
  // plus 1 s). Idempotent. Blocks: call it from a worker.
  [[nodiscard]] bool Stop();

  [[nodiscard]] CaptureState state() const noexcept;
  // The error the first consumer to end reported, since the last Start.
  [[nodiscard]] std::optional<Error> ended() const;
  // The last start's channels, which the merge drains, and open objects; null before a start.
  [[nodiscard]] std::shared_ptr<RecordChannel> manifest_channel() const;
  [[nodiscard]] std::shared_ptr<RecordChannel> kernel_channel() const;
  [[nodiscard]] std::shared_ptr<const OpenObjects> open_objects() const;
  // Both channels' counts and the sessions' losses; logs each reason's first WARN. Queries the
  // sessions: call it from a worker.
  [[nodiscard]] LossCounts PollLosses();

 private:
  struct Shared;

  std::shared_ptr<Shared> shared_;
};

}  // namespace qi::capture
