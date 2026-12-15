#pragma once

#include <cstdint>
#include <functional>
#include <utility>

#include "qi/common/expected.h"

namespace qi::services {

inline constexpr std::uint32_t kErrorCancelled = 1223;       // ERROR_CANCELLED
inline constexpr std::uint32_t kErrorInvalidParameter = 87;  // ERROR_INVALID_PARAMETER

// The one result of a service operation, run on the controller thread through the Dispatcher
// with the generation the controller passed: the value, the failure, or ERROR_CANCELLED for an
// operation canceled before it finished. Not run once the Dispatcher is closed.
template <typename T>
using Completion = std::move_only_function<void(std::uint64_t generation, Result<T> result)>;

// The results of a continuous operation, each run on the controller thread through the
// Dispatcher with the generation the controller passed.
template <typename T>
using Updates = std::move_only_function<void(std::uint64_t generation, const T& update)>;

// One period of a service's RunEvery, on the controller thread.
using Tick = std::move_only_function<void(std::uint64_t generation)>;

// Cancels one service operation: stops its task's std::stop_token, and a queued task never runs.
// The completion still runs, with ERROR_CANCELLED unless the task finished first. An empty ticket
// cancels nothing.
class Ticket {
 public:
  Ticket() noexcept = default;
  explicit Ticket(std::move_only_function<void()> cancel) noexcept : cancel_(std::move(cancel)) {}

  void Cancel() {
    if (cancel_) {
      cancel_();
    }
  }

 private:
  std::move_only_function<void()> cancel_;
};

}  // namespace qi::services
