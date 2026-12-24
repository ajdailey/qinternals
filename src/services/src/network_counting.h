#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>

#include "coalesced_watch.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/kernel_network.h"
#include "qi/native/performance_clock.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_counters_service.h"
#include "qi/services/operation.h"
#include "qi/workers/workers.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class Dispatcher;
}  // namespace qi::workers

namespace qi::services::detail {

// Each decoded event with its time stamp (native::EtwEvent::timestamp), on the consumer thread.
// Must not throw.
using CounterSink = std::function<void(const etw::NetworkEvent& event, std::int64_t timestamp)>;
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
  // The clock of the events' time stamps, now.
  [[nodiscard]] virtual native::PerformanceClock Clock() = 0;
  // Starts the session and its consumer. Blocks briefly: called on a worker.
  [[nodiscard]] virtual Result<std::unique_ptr<CounterRun>> Start(CounterSink sink,
                                                                  CounterEnded ended) = 0;
  // Stops this process's session by its name, outside any run: shutdown's way out when a worker
  // has not returned from a session call.
  [[nodiscard]] virtual Result<void> StopByName() = 0;
};

[[nodiscard]] std::unique_ptr<CounterSource> MakeSystemCounterSource(workers::Workers& workers);

// MakeNetworkCountersService over `source`.
[[nodiscard]] std::unique_ptr<NetworkCountersService> MakeNetworkCountersService(
    const NetworkCountersContext& context, std::unique_ptr<CounterSource> source);

// NetworkCountersService over a CounterSource. Count and Stop run on the controller thread and
// touch no lock a worker holds across a call: the start, the update and the stop run on the I/O
// pool, one attempt at a time under the attempt's etw::SessionLock. Shutdown step 4 and the
// destructor take that lock within 1 s to stop a session left running, or stop the session by its
// name.
//
// The session runs while one subscriber counts. Each subscriber has its own CoalescedWatch, and
// with it its generation; one timer at the latest Count's interval publishes the counts once and
// offers them to every subscriber. The last Stop posts the session's stop through the Dispatcher:
// a Count before that task runs keeps the session, so a switch between the two lists, which hides
// one before it shows the other, keeps the counts. After shutdown step 1 the Dispatcher drops the
// task and step 4 stops the session. A task delivers nothing to a subscriber once a Stop of that
// subscriber has come after the Count that submitted it.
class NetworkCounting {
 public:
  NetworkCounting(workers::Workers& workers, workers::Dispatcher& dispatcher, LogSink& log,
                  std::unique_ptr<CounterSource> source);
  NetworkCounting(const NetworkCounting&) = delete;
  NetworkCounting& operator=(const NetworkCounting&) = delete;
  NetworkCounting(NetworkCounting&&) = delete;
  NetworkCounting& operator=(NetworkCounting&&) = delete;
  ~NetworkCounting();

  void Count(CounterSubscriber subscriber, std::chrono::milliseconds interval,
             std::uint64_t generation, Updates<CounterUpdate> updates);
  void Stop(CounterSubscriber subscriber);

 private:
  struct State;    // The worker side, under the attempt's lock.
  struct Session;  // The controller thread's side, which the posted stop reaches.
  using Watch = CoalescedWatch<CounterUpdate>;
  using Watches = std::array<Watch, kCounterSubscriberCount>;

  // Each subscriber's watch epoch now, which a task offers against.
  [[nodiscard]] std::array<std::uint64_t, kCounterSubscriberCount> Epochs() const;

  workers::Dispatcher* dispatcher_;
  std::shared_ptr<State> state_;
  std::shared_ptr<Session> session_;
  Watches watches_;
  std::array<bool, kCounterSubscriberCount> counting_{};  // Between a Count and a Stop.
  workers::TimerHandle timer_;
};

}  // namespace qi::services::detail
