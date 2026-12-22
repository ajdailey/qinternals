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
#include "qi/native/etw_calls.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::capture {

// A session the capture started.
class CaptureSession {
 public:
  CaptureSession() = default;
  CaptureSession(const CaptureSession&) = delete;
  CaptureSession& operator=(const CaptureSession&) = delete;
  CaptureSession(CaptureSession&&) = delete;
  CaptureSession& operator=(CaptureSession&&) = delete;
  virtual ~CaptureSession() = default;

  // Opens the session's trace, its events delivered to `sink`.
  [[nodiscard]] virtual Result<std::shared_ptr<etw::TraceSource>> Open(
      std::shared_ptr<native::EtwEventSink> sink) = 0;
  [[nodiscard]] virtual Result<void> EnableProviders() = 0;
  [[nodiscard]] virtual Result<native::EtwLosses> Losses() = 0;
  virtual void Stop() noexcept = 0;
};

// Where the capture's sessions, open objects and event layouts come from.
class CaptureBackend {
 public:
  CaptureBackend() = default;
  CaptureBackend(const CaptureBackend&) = delete;
  CaptureBackend& operator=(const CaptureBackend&) = delete;
  CaptureBackend(CaptureBackend&&) = delete;
  CaptureBackend& operator=(CaptureBackend&&) = delete;
  virtual ~CaptureBackend() = default;

  [[nodiscard]] virtual bool Elevated() = 0;
  [[nodiscard]] virtual OpenObjects ReadOpenObjects(const std::stop_token& stop) = 0;
  // Starts the session; no provider is enabled yet.
  [[nodiscard]] virtual Result<std::unique_ptr<CaptureSession>> Start(
      const etw::SessionSpec& spec) = 0;
  // Stops this process's session of the spec's kind by its name, outside any session owner.
  [[nodiscard]] virtual Result<void> StopByName(const etw::SessionSpec& spec) = 0;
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
  kEnded,  // A consumer ended while starting or running; Stop clears it.
};

// The capture's sessions and their consumers. Start: probe (elevation), open-handle snapshot,
// both sessions, both consumers (qi-etw-manifest, qi-etw-kernel), then the manifest providers.
// Stop: close both traces, wait for both consumers, stop both sessions. Both run on a worker under
// one std::timed_mutex held across the session calls, as NetworkCounting's: shutdown step 4 waits
// 1 s for it, then stops both sessions by name and logs one WARN. A consumer that ends moves the
// state to kEnded at once, from kStarting or kRunning, and never back. Thread-safe.
class CaptureSessions {
 public:
  CaptureSessions(workers::Workers& workers, LogSink& log, std::unique_ptr<CaptureBackend> backend);
  CaptureSessions(const CaptureSessions&) = delete;
  CaptureSessions& operator=(const CaptureSessions&) = delete;
  CaptureSessions(CaptureSessions&&) = delete;
  CaptureSessions& operator=(CaptureSessions&&) = delete;
  // Stops a running capture, as shutdown step 4 does.
  ~CaptureSessions();

  // Fails with ERROR_INVALID_STATE unless stopped, ERROR_ACCESS_DENIED unelevated, ERROR_CANCELLED
  // when `stop` comes during the open-handle snapshot, or the first failed call; a failed start
  // leaves nothing running. Blocks: call it from a worker.
  [[nodiscard]] Result<void> Start(const CaptureOptions& options, const std::stop_token& stop);
  // Idempotent. Blocks: call it from a worker.
  void Stop();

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
