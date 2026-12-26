#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>

#include "qi/common/error.h"

namespace qi::services {

// A counters session's state, as one list (CounterSubscriber) sees it.
enum class CounterStatus : std::uint8_t {
  kOff,            // The list does not count: hidden, or qi network, which never shows it.
  kStarting,       // Shown; no update has arrived yet and a pause kept no table.
  kAdministrator,  // Not elevated: no session is attempted.
  kCounting,       // The session runs, or a table a pause kept shows before its first update.
  kUnavailable,    // The session did not start, or its consumer ended: CounterUpdateOf::error.
};

// One delivery of CountersService::Count. `Table` is what the session counted.
template <typename Table>
struct CounterUpdateOf {
  CounterStatus status = CounterStatus::kOff;
  std::chrono::system_clock::time_point since{};  // The session's start, which counts run from.
  std::shared_ptr<const Table> table{};           // Null unless kCounting.
  std::uint64_t events_lost = 0;                  // EventsLost plus RealTimeBuffersLost.
  std::optional<Error> error{};                   // Why the status is kUnavailable.
};

}  // namespace qi::services
