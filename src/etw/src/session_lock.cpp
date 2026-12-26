#include "qi/etw/session_lock.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::etw {

SessionLock::SessionLock(LogSink& log, std::wstring component, std::wstring what, Stops stops)
    : log_(&log),
      component_(std::move(component)),
      what_(std::move(what)),
      stops_(std::move(stops)) {}

std::unique_lock<std::timed_mutex> SessionLock::Lock() {
  return std::unique_lock<std::timed_mutex>(mutex_);
}

std::unique_lock<std::timed_mutex> SessionLock::TryLock() { return {mutex_, std::try_to_lock}; }

void SessionLock::StopAll() noexcept { StopBy(std::chrono::steady_clock::now() + kStopLockBound); }

void SessionLock::StopBy(std::chrono::steady_clock::time_point deadline) noexcept {
  try {
    std::unique_lock lock(mutex_, std::defer_lock);
    if (lock.try_lock_until(deadline)) {
      stops_.locked();
      return;
    }
    const Result<void> stopped = stops_.by_name();
    log_->Write(LogLevel::kWarn, component_,
                what_ + L": a session call has not returned; stop by name: " +
                    (stopped ? std::wstring(L"done") : stopped.error().ToString()));
  } catch (...) {
    return;  // Out of memory in the WARN: the sessions were stopped.
  }
}

void SessionLock::StopAtShutdown(workers::Workers& workers, const std::wstring& step,
                                 std::weak_ptr<const void> holder) {
  workers.AddShutdownStep(workers::Phase::kStopSessions, step,
                          [this, &workers, holder = std::move(holder)] {
                            if (const std::shared_ptr<const void> alive = holder.lock()) {
                              StopBy(workers.phase_began() + kStopLockBound);
                            }
                          });
}

}  // namespace qi::etw
