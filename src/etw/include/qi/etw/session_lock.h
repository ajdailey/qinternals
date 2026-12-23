#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "qi/common/expected.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::etw {

// How long StopAll waits for a session call to return before it stops the sessions by name.
inline constexpr std::chrono::seconds kStopLockBound{1};

// The lock a component holds across its ETW session calls (start, update, stop), so one call runs
// at a time and two starts never share a session name, and the bounded stop of shutdown step 4
// and the component's destructor. StopAll waits kStopLockBound for the lock and runs Stops::locked
// under it. Past the bound a worker is still inside a session call (a slow StartTraceW): StopAll
// runs Stops::by_name instead and logs one WARN. services::NetworkCounting, capture's
// CaptureSessions and the map-file rundown each own one.
//
// Lock order: this lock first. Code under it may take a lock that is held for no call (a
// component's view or failure lock); no code takes this lock while it holds another.
class SessionLock {
 public:
  struct Stops {
    std::function<void()> locked;           // Under the lock: stops every session. Must not throw.
    std::function<Result<void>()> by_name;  // Without the lock: stops each session by its name.
  };

  // `what` starts the WARN ("network counters"); `component` is its log component.
  SessionLock(LogSink& log, std::wstring component, std::wstring what, Stops stops);

  // Held across each session call. Blocks while another call holds it.
  [[nodiscard]] std::unique_lock<std::timed_mutex> Lock();
  // The lock when no call holds it, else no lock: for a periodic call that can skip a turn, so it
  // never queues in front of a stop.
  [[nodiscard]] std::unique_lock<std::timed_mutex> TryLock();
  // Shutdown step 4 and the owning component's destructor.
  void StopAll() noexcept;
  // Registers shutdown step 4 (`step`): StopAll while `holder` exists. `holder` must own this
  // object, so the step neither keeps the component alive nor outlives it.
  void StopAtShutdown(workers::Workers& workers, const std::wstring& step,
                      std::weak_ptr<const void> holder);

 private:
  LogSink* log_;
  std::wstring component_;
  std::wstring what_;
  Stops stops_;
  std::timed_mutex mutex_;
};

}  // namespace qi::etw
