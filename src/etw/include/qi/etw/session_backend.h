#pragma once

#include <memory>

#include "qi/common/expected.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {

// A session started through a SessionBackend.
class TraceSession {
 public:
  TraceSession() = default;
  TraceSession(const TraceSession&) = delete;
  TraceSession& operator=(const TraceSession&) = delete;
  TraceSession(TraceSession&&) = delete;
  TraceSession& operator=(TraceSession&&) = delete;
  virtual ~TraceSession() = default;

  // Opens the session's trace, its events delivered to `sink`.
  [[nodiscard]] virtual Result<std::shared_ptr<TraceSource>> Open(
      std::shared_ptr<native::EtwEventSink> sink) = 0;
  [[nodiscard]] virtual Result<void> EnableProviders() = 0;
  [[nodiscard]] virtual Result<native::EtwLosses> Losses() = 0;
  // ControlTraceW stop: the consumer receives the last buffers, then ProcessTrace returns.
  virtual void Stop() noexcept = 0;
};

// Where a component's sessions come from: this process's etw sessions outside tests.
class SessionBackend {
 public:
  SessionBackend() = default;
  SessionBackend(const SessionBackend&) = delete;
  SessionBackend& operator=(const SessionBackend&) = delete;
  SessionBackend(SessionBackend&&) = delete;
  SessionBackend& operator=(SessionBackend&&) = delete;
  virtual ~SessionBackend() = default;

  [[nodiscard]] virtual bool Elevated() = 0;
  // Starts the session; no provider is enabled yet.
  [[nodiscard]] virtual Result<std::unique_ptr<TraceSession>> Start(const SessionSpec& spec) = 0;
  // Stops this process's session of the spec's kind by its name, outside any TraceSession.
  [[nodiscard]] virtual Result<void> StopByName(const SessionSpec& spec) = 0;
};

// Session::Start under this process's key, its trace through OpenRealTimeSource.
[[nodiscard]] std::unique_ptr<SessionBackend> MakeSystemSessionBackend();

}  // namespace qi::etw
