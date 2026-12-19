#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>

#include "coalesced_watch.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/kernel_network.h"
#include "qi/services/network_counters.h"
#include "qi/services/operation.h"
#include "qi/workers/workers.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class Dispatcher;
}  // namespace qi::workers

namespace qi::services::detail {

// Each decoded event, on the consumer thread. Must not throw.
using CounterSink = std::function<void(const etw::NetworkEvent& event)>;
// Once, on the consumer thread, when the session fails: a decode error or the consumer's end.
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

  // EventsLost plus RealTimeBuffersLost so far.
  [[nodiscard]] virtual Result<std::uint64_t> Lost() = 0;
};

// Where counters sessions come from: the Kernel-Network session over etw on this system.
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
  // Starts the session and its consumer. Blocks briefly: called on a worker.
  [[nodiscard]] virtual Result<std::unique_ptr<CounterRun>> Start(CounterSink sink,
                                                                  CounterEnded ended) = 0;
  // Stops this process's session by its name, outside any run: shutdown's way out when a worker
  // has not returned from a session call.
  [[nodiscard]] virtual Result<void> StopByName() = 0;
};

[[nodiscard]] std::unique_ptr<CounterSource> MakeSystemCounterSource(workers::Workers& workers);

// NetworkService::Count and StopCounting over a CounterSource. Count and Stop run on the
// controller thread and touch no lock a worker holds across a call: the start, the update and the
// stop run on the I/O pool, one attempt at a time under the attempt's lock. Shutdown step 4 takes
// that lock within 1 s to stop a session left running, or stops the session by its name. A task
// delivers nothing once a Stop has come after the Count that submitted it.
class NetworkCounting {
 public:
  NetworkCounting(workers::Workers& workers, workers::Dispatcher& dispatcher, LogSink& log,
                  std::unique_ptr<CounterSource> source);
  NetworkCounting(const NetworkCounting&) = delete;
  NetworkCounting& operator=(const NetworkCounting&) = delete;
  NetworkCounting(NetworkCounting&&) = delete;
  NetworkCounting& operator=(NetworkCounting&&) = delete;
  ~NetworkCounting();

  void Count(std::chrono::milliseconds interval, std::uint64_t generation,
             Updates<CounterUpdate> updates);
  void Stop();

 private:
  struct State;

  workers::Workers* workers_;
  std::shared_ptr<State> state_;
  CoalescedWatch<CounterUpdate> watch_;
  workers::TimerHandle timer_;
  std::uint64_t attempts_ = 0;  // Attempts started; the current one's token.
  bool counting_ = false;       // Between Count and Stop.
};

}  // namespace qi::services::detail
