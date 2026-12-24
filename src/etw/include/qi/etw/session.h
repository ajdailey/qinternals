#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/native/etw_calls.h"
#include "qi/native/etw_owners.h"

namespace qi::etw {

inline constexpr std::uint8_t kTraceLevelVerbose = 5;  // TRACE_LEVEL_VERBOSE.

// The default buffers of a session, provisional until the capture's event rates are measured.
inline constexpr std::uint32_t kDefaultBufferKib = 1024;
inline constexpr std::uint32_t kDefaultMinimumBuffers = 64;
inline constexpr std::uint32_t kDefaultMaximumBuffers = 1024;

// A session to start. A buffer value or flush timer of 0 is the system's choice.
struct SessionSpec {
  std::wstring kind;  // Lower-case ASCII letters: the <kind> of the session name.
  native::EtwLoggerMode mode = native::EtwLoggerMode::kRealTime;
  std::vector<native::EtwProvider> providers{};  // Real time only.
  std::uint32_t classic_flags = 0;               // System logger only: EVENT_TRACE_FLAG_* bits.
  std::uint32_t buffer_kib = kDefaultBufferKib;
  std::uint32_t minimum_buffers = kDefaultMinimumBuffers;
  std::uint32_t maximum_buffers = kDefaultMaximumBuffers;
  std::chrono::seconds flush_timer{1};  // Whole seconds: the documented FlushTimer unit.
  bool stacks = true;                   // false enables every provider without its stacks.
};

// Enables `provider` through `enable`, with its stack filter, and once more without the filter when
// that fails. Returns why the filter was left out; nullopt when it was not.
[[nodiscard]] Result<std::optional<Error>> EnableWithStackFilter(
    const native::EtwProvider& provider,
    const std::function<Result<void>(const native::EtwProvider&)>& enable);

// One real-time session this process started, stopped when destroyed or by Stop. A move-only
// owner; not thread-safe.
class Session {
 public:
  Session() noexcept = default;

  // Starts real-time session SessionName(spec.kind, owner) in the spec's mode, with its buffers,
  // flush timer and classic flags; no provider is enabled yet. A session of that name, left by an
  // earlier start in this process, is stopped and the start made once more.
  [[nodiscard]] static Result<Session> Start(const SessionSpec& spec, const ProcessKey& owner);
  // Enables each provider of the spec, with its stacks while the spec's `stacks` is set. Call it
  // once the consumer is open, so the first buffers have a reader. Fails with the first provider
  // that fails; the session is stopped then. A provider whose stack filter Windows refuses is
  // enabled without it, all its events with stacks: the value is the last such refusal.
  [[nodiscard]] Result<std::optional<Error>> EnableProviders();

  [[nodiscard]] bool IsOpen() const noexcept { return session_.IsOpen(); }
  [[nodiscard]] const std::wstring& name() const noexcept { return session_.name(); }
  // Hands the partly filled buffers to the consumer (native::FlushSession).
  [[nodiscard]] Result<void> Flush() const;
  // Adds the filter callback initiations to a system-logger session (native::EnableFilterEvents).
  [[nodiscard]] Result<void> EnableFilterEvents() const;
  // EventsLost and RealTimeBuffersLost so far.
  [[nodiscard]] Result<native::EtwLosses> Losses() const;
  // ControlTraceW stop, with the session's final losses (native::EtwSession::Stop). Again after a
  // stop: no losses.
  [[nodiscard]] Result<native::EtwLosses> Stop();
  // The stop by name, for a session Stop failed on (native::EtwSession::StopByName).
  [[nodiscard]] Result<void> StopByName();

 private:
  Session(native::EtwSession session, std::vector<native::EtwProvider> providers) noexcept
      : session_(std::move(session)), providers_(std::move(providers)) {}

  native::EtwSession session_;
  std::vector<native::EtwProvider> providers_;
};

// This process's key (PID and create time), for its session names.
[[nodiscard]] Result<ProcessKey> ThisProcessKey();

}  // namespace qi::etw
