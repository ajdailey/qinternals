#pragma once

#include <chrono>
#include <cstdint>

#include "qi/services/busy.h"
#include "qi/services/operation.h"

namespace qi::services {

// How long Restart waits for the elevated instance's window.
inline constexpr std::chrono::milliseconds kRestartBound{10000};

// File > Restart as Administrator. Called on the controller thread.
class RestartService {
 public:
  RestartService() = default;
  RestartService(const RestartService&) = delete;
  RestartService& operator=(const RestartService&) = delete;
  RestartService(RestartService&&) = delete;
  RestartService& operator=(RestartService&&) = delete;
  virtual ~RestartService() = default;

  // Busy: starts this program elevated with its own arguments, on the I/O pool, and completes once
  // the new instance's window shows. Fails with ERROR_CANCELLED when the administrator prompt is
  // declined, ERROR_PROCESS_ABORTED when the new instance ends first, ERROR_TIMEOUT past
  // kRestartBound after the prompt, or the launch's error; each is logged at WARN. A cancel ends
  // the operation within 50 ms, also while the prompt is open; the prompt stays until it is
  // answered or the program ends.
  [[nodiscard]] virtual Ticket Restart(std::uint64_t generation, BusyGuard busy,
                                       Completion<void> done) = 0;
};

}  // namespace qi::services
