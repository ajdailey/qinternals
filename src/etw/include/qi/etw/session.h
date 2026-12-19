#pragma once

#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/native/etw_calls.h"
#include "qi/native/etw_owners.h"

namespace qi::etw {

struct SessionSpec {
  std::wstring kind;  // Lower-case ASCII letters: the <kind> of the session name.
  std::vector<native::EtwProvider> providers{};
};

// One real-time session this process started, stopped when destroyed or by Stop. A move-only
// owner; not thread-safe.
class Session {
 public:
  Session() noexcept = default;

  // Starts real-time session SessionName(spec.kind, owner) with the system's buffer settings; no
  // provider is enabled yet. A session of that name, left by an earlier start in this process, is
  // stopped and the start made once more.
  [[nodiscard]] static Result<Session> Start(const SessionSpec& spec, const ProcessKey& owner);
  // Enables each provider of the spec. Call it once the consumer is open, so the first buffers have
  // a reader. Fails with the first provider that fails; the session is stopped then.
  [[nodiscard]] Result<void> EnableProviders();

  [[nodiscard]] bool IsOpen() const noexcept { return session_.IsOpen(); }
  [[nodiscard]] const std::wstring& name() const noexcept { return session_.name(); }
  // EventsLost and RealTimeBuffersLost so far.
  [[nodiscard]] Result<native::EtwLosses> Losses() const;
  // ControlTraceW stop. Idempotent.
  void Stop() noexcept;

 private:
  Session(native::EtwSession session, std::vector<native::EtwProvider> providers) noexcept
      : session_(std::move(session)), providers_(std::move(providers)) {}

  native::EtwSession session_;
  std::vector<native::EtwProvider> providers_;
};

// This process's key (PID and create time), for its session names.
[[nodiscard]] Result<ProcessKey> ThisProcessKey();

}  // namespace qi::etw
