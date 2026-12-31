#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/session_backend.h"
#include "qi/native/performance_clock.h"

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::etw {
struct DiskEvent;
struct NetworkEvent;
}  // namespace qi::etw

namespace qi::services::detail {

// Each decoded event with its time stamp (native::EtwEvent::timestamp), on the consumer thread.
// Must not throw.
template <typename Event>
using CounterSink = std::function<void(const Event& event, std::int64_t timestamp)>;
// Once, on the consumer thread, when the session fails: the consumer's end, or no memory.
// Must not throw.
using CounterEnded = std::function<void(const Error& error)>;

// A running counters session. Destroying it closes the trace, then stops the session.
class CounterRun {
 public:
  CounterRun() = default;
  CounterRun(const CounterRun&) = delete;
  CounterRun& operator=(const CounterRun&) = delete;
  CounterRun(CounterRun&&) = delete;
  CounterRun& operator=(CounterRun&&) = delete;
  virtual ~CounterRun() = default;

  // EventsLost plus RealTimeBuffersLost so far, and the events that could not be decoded.
  [[nodiscard]] virtual Result<std::uint64_t> Lost() = 0;
  // Why nothing is counted: the first event that could not be decoded, while none could. A build
  // whose events have another layout stays here; one malformed event among others does not.
  [[nodiscard]] virtual std::optional<Error> Undecoded() = 0;
};

// Where the counters sessions of one kind of event come from: a provider's session over etw on this
// system.
template <typename Event>
class CounterSource {
 public:
  CounterSource() = default;
  CounterSource(const CounterSource&) = delete;
  CounterSource& operator=(const CounterSource&) = delete;
  CounterSource(CounterSource&&) = delete;
  CounterSource& operator=(CounterSource&&) = delete;
  virtual ~CounterSource() = default;

  // Whether this process may start a session: elevated.
  [[nodiscard]] virtual bool Elevated() = 0;
  // The clock of the events' time stamps, now.
  [[nodiscard]] virtual native::PerformanceClock Clock() = 0;
  // Starts the session and its consumer. Blocks briefly: called on a worker.
  [[nodiscard]] virtual Result<std::unique_ptr<CounterRun>> Start(CounterSink<Event> sink,
                                                                  CounterEnded ended) = 0;
  // Stops this process's session by its name, outside any run: shutdown's way out when a worker
  // has not returned from a session call.
  [[nodiscard]] virtual Result<void> StopByName() = 0;
};

// The Kernel-Network session.
[[nodiscard]] std::unique_ptr<CounterSource<etw::NetworkEvent>> MakeNetworkCounterSource(
    workers::Workers& workers);
// The Kernel-Disk session, through `backend`.
[[nodiscard]] std::unique_ptr<CounterSource<etw::DiskEvent>> MakeDiskCounterSource(
    workers::Workers& workers,
    std::unique_ptr<etw::SessionBackend> backend = etw::MakeSystemSessionBackend());

}  // namespace qi::services::detail
