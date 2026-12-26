#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>

#include "qi/common/expected.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/native/etw_calls.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::etw {

// A kernel session that runs only for the events Windows logs at its start and its stop: what is
// open or mapped at that time. Its etw::SessionLock covers the session calls and none of the waits;
// shutdown step 4 stops a run's session.
class RundownSession {
 public:
  static constexpr std::chrono::seconds kDefaultCallBound{1};

  struct Options {
    std::wstring what;   // Starts every error and WARN: "map-file rundown".
    SessionSpec spec{};  // Its kind also names the consumer's thread.
    // A session stopped before ProcessTrace has attached delivers nothing. A run waits for the
    // consumer's thread to call it, and fails past this bound;
    std::chrono::milliseconds call_bound{kDefaultCallBound};
    // from the call it waits this long for the first event before it stops the session.
    std::chrono::milliseconds attach_bound{};
    // Without an event by then the run fails; else it stops the session all the same.
    bool needs_event = true;
    std::chrono::milliseconds drain_bound{};  // From the stop to the last event.
  };
  // What a run's end tells.
  struct End {
    std::optional<native::EtwLosses> losses;  // nullopt when the stop did not return them.
    std::chrono::milliseconds start_to_stop{};
    std::chrono::milliseconds stop_to_drained{};
  };

  // `backend` can be shared with other sessions' owners.
  RundownSession(workers::Workers& workers, LogSink& log, std::shared_ptr<SessionBackend> backend,
                 Options options);

  // One run: `on_event` gets every event on the consumer's thread. It can throw: the run fails
  // then. A failed run can return while it still runs, so it owns what it writes to. Fails with
  // ERROR_CANCELLED on `stop` and the shutdown, else with the first failed call, wait or consumer.
  // Blocks: call it from a worker, one run at a time.
  [[nodiscard]] Result<End> Run(std::function<void(const native::EtwEvent&)> on_event,
                                const std::stop_token& stop);

 private:
  struct Shared;

  std::shared_ptr<Shared> shared_;
};

}  // namespace qi::etw
