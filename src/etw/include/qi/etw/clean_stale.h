#pragma once

#include <optional>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::etw {

// The session calls CleanStale makes.
class SessionControl {
 public:
  SessionControl() = default;
  SessionControl(const SessionControl&) = delete;
  SessionControl& operator=(const SessionControl&) = delete;
  SessionControl(SessionControl&&) = delete;
  SessionControl& operator=(SessionControl&&) = delete;
  virtual ~SessionControl() = default;

  [[nodiscard]] virtual Result<std::vector<std::wstring>> List() = 0;
  [[nodiscard]] virtual Result<void> Stop(const std::wstring& name) = 0;
  // False only when no running process has `owner`'s PID and create time; a process this token
  // cannot open counts as running.
  [[nodiscard]] virtual bool Exists(const ProcessKey& owner) = 0;
};

struct StaleSessions {
  std::vector<std::wstring> stopped{};
  std::vector<Error> failures{};  // A stop that failed, or the list.
};

// Stops every session named QInternals-<kind>-<pid>-<create time> (ParseSessionName) whose owner
// no longer exists: a process that ended without its shutdown leaves its real-time sessions
// running. A running instance's sessions, QInternals-Boot and every other name stay.
[[nodiscard]] StaleSessions CleanStale(SessionControl& control);

// CleanStale over this system, each stopped session logged at INFO and each failure at WARN under
// component `etw`. Not elevated, nothing is listed: a standard user can neither start nor stop
// such a session. Blocks: call it from a worker.
void CleanStale(LogSink& log);

}  // namespace qi::etw
