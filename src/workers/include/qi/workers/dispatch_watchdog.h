#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>

#include "qi/common/log_sink.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/workers.h"

namespace qi::workers {

inline constexpr std::chrono::milliseconds kWatchdogPeriod{250};
inline constexpr std::chrono::milliseconds kWatchdogThreshold{100};

struct WatchdogConfig {
  std::chrono::milliseconds period = kWatchdogPeriod;        // Between probes.
  std::chrono::milliseconds threshold = kWatchdogThreshold;  // A probe waiting longer is a stall.
};

// The debug watchdog of a Dispatcher's thread: a qi-watchdog thread posts a probe through
// `dispatcher` every period, one at a time. A probe still queued after the threshold is a stall:
// the watchdog captures the stack of `thread_id` (the thread that drains the dispatcher) while it
// is stalled and logs it at WARN; when the probe runs, the delay is logged at WARN. Each probe is
// checked at the threshold before the next is posted, so probes are at least
// max(period, threshold) + 1 ms apart: a threshold above the period stretches the spacing, which
// keeps one probe in flight.
// Stops at the shutdown's cancel step. `workers`, `dispatcher` and `log` outlive the shutdown join.
class DispatchWatchdog {
 public:
  DispatchWatchdog(Workers& workers, Dispatcher& dispatcher, LogSink& log, std::uint32_t thread_id,
                   WatchdogConfig config = {});
  DispatchWatchdog(const DispatchWatchdog&) = delete;
  DispatchWatchdog& operator=(const DispatchWatchdog&) = delete;
  DispatchWatchdog(DispatchWatchdog&&) = delete;
  DispatchWatchdog& operator=(DispatchWatchdog&&) = delete;
  ~DispatchWatchdog() = default;

  // Stalls detected so far.
  [[nodiscard]] std::uint64_t stalls() const noexcept;

  // Shared by the watchdog thread and the posted probes, which can outlive the object.
  struct State;

 private:
  std::shared_ptr<State> state_;
};

}  // namespace qi::workers
