#pragma once

#include <memory>
#include <optional>
#include <string_view>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/native/etw_calls.h"

namespace qi {
class LogSink;
}  // namespace qi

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
  // The value: why a provider was enabled without its stack filter (Session::EnableProviders).
  [[nodiscard]] virtual Result<std::optional<Error>> EnableProviders() = 0;
  // Hands the partly filled buffers to the consumer.
  [[nodiscard]] virtual Result<void> Flush() = 0;
  // Adds the filter callback initiations to a system-logger session. A failure means this Windows
  // build does not offer them, and changes nothing else.
  [[nodiscard]] virtual Result<void> EnableFilterEvents() = 0;
  [[nodiscard]] virtual Result<native::EtwLosses> Losses() = 0;
  // ControlTraceW stop, with the session's final losses: the consumer receives the last buffers,
  // then ProcessTrace returns. ERROR_WMI_INSTANCE_NOT_FOUND when the session no longer runs.
  [[nodiscard]] virtual Result<native::EtwLosses> Stop() = 0;
  // The stop by the session's name, for a session Stop failed on. Once it succeeds this object
  // holds no session.
  [[nodiscard]] virtual Result<void> StopByName() = 0;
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

// Stops `session`, of kind `kind`, and returns its final losses; nullopt when the stop did not
// return them. A stop that fails while the session runs is made again by name, with one WARN under
// `component`.
[[nodiscard]] std::optional<native::EtwLosses> StopSession(TraceSession& session,
                                                           std::wstring_view kind, LogSink& log,
                                                           std::wstring_view component) noexcept;

// Session::Start under this process's key, its trace through OpenRealTimeSource.
[[nodiscard]] std::unique_ptr<SessionBackend> MakeSystemSessionBackend();

}  // namespace qi::etw
