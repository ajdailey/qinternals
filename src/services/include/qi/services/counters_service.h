#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>

#include "qi/services/counters.h"
#include "qi/services/operation.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class Dispatcher;
class Workers;
}  // namespace qi::workers

namespace qi::services {

// A list that shows a counters session's counts.
enum class CounterSubscriber : std::uint8_t {
  kNetworkList,  // The Network tab.
  kProcessList,  // The Processes tab: its Network or Disk column.
};
inline constexpr std::size_t kCounterSubscriberCount = 2;

// A counters session, one of its kind per process, shared by the lists that show its counts
// (NetworkCountersService, DiskCountersService). Called on the controller thread; every update
// arrives there through the Dispatcher.
template <typename Table>
class CountersService {
 public:
  using Update = CounterUpdateOf<Table>;

  CountersService() = default;
  CountersService(const CountersService&) = delete;
  CountersService& operator=(const CountersService&) = delete;
  CountersService(CountersService&&) = delete;
  CountersService& operator=(CountersService&&) = delete;
  virtual ~CountersService() = default;

  // Continuous: `subscriber` counts. The session starts on the I/O pool unless it runs already, and
  // a running session keeps its counts. Its state reaches each counting subscriber with that
  // subscriber's `generation`: once started, at once for a subscriber joining a running session,
  // then every `interval`, coalesced. The latest Count's interval holds for every subscriber; a
  // later Count of the same subscriber replaces `updates`.
  // Not elevated, no session is attempted (kAdministrator). A session that does not start, or
  // whose consumer ends, is kUnavailable with the error, logged once at WARN; the next start
  // after the session stopped tries again.
  virtual void Count(CounterSubscriber subscriber, std::chrono::milliseconds interval,
                     std::uint64_t generation, Updates<Update> updates) = 0;
  // Nothing more reaches `subscriber`. The last subscriber's Stop posts the session's stop through
  // the Dispatcher, and a Count before that task runs keeps the session and its counts; the stop
  // itself runs on the I/O pool. Shutdown step 4 stops a session still running.
  virtual void Stop(CounterSubscriber subscriber) = 0;
};

// What a counters service uses; each pointer outlives the service. The service stays until
// Workers' shutdown has joined its threads, since a queued task uses it, and goes before the
// Workers object.
struct CountersContext {
  workers::Workers* workers = nullptr;
  workers::Dispatcher* dispatcher = nullptr;
  LogSink* log = nullptr;
};

}  // namespace qi::services
