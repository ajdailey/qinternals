#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qi/services/busy.h"
#include "qi/services/operation.h"

namespace qi::services {

using LogLines = std::shared_ptr<const std::vector<std::wstring>>;

// The WARN and ERROR lines logged since the last ResetWarnings.
struct Warnings {
  std::uint64_t count = 0;

  friend bool operator==(const Warnings&, const Warnings&) = default;
};

// The application log for the Help menu and the status-bar marker. Called on the controller
// thread; every result arrives there through the Dispatcher. Each busy method requires a guard
// raising the busy count (std::logic_error and nothing runs otherwise), released on the
// controller thread before `done` runs. Each failure is also logged at WARN, or at ERROR when the
// log itself refuses the debug log file; ERROR_BUSY, an attach already running, is not logged.
class LogService {
 public:
  LogService() = default;
  LogService(const LogService&) = delete;
  LogService& operator=(const LogService&) = delete;
  LogService(LogService&&) = delete;
  LogService& operator=(LogService&&) = delete;
  virtual ~LogService() = default;

  // Busy: the recent lines, oldest first, copied on the CPU pool.
  [[nodiscard]] virtual Ticket ReadRecentLines(std::uint64_t generation, BusyGuard busy,
                                               Completion<LogLines> done) = 0;
  // Continuous: the warnings since the last ResetWarnings, now and after each WARN or ERROR line,
  // coalesced, until StopWatchingWarnings or a later WatchWarnings, which replaces `updates`.
  virtual void WatchWarnings(std::uint64_t generation, Updates<Warnings> updates) = 0;
  virtual void StopWatchingWarnings() = 0;
  // Sets the WARN and ERROR count to 0 (Show Log opened). Does not block.
  virtual void ResetWarnings() = 0;

  // The attached debug log file's path; nullopt when none is attached. Does not block.
  [[nodiscard]] virtual std::optional<std::wstring> log_file() const = 0;
  // Busy, I/O pool: attaches the debug log file (`attach`) or detaches it, then saves log.file.
  // Delivers the attached file's path, or nullopt once detached.
  [[nodiscard]] virtual Ticket SetDebugLogFile(bool attach, std::uint64_t generation,
                                               BusyGuard busy,
                                               Completion<std::optional<std::wstring>> done) = 0;
  // Busy, I/O pool: creates the logs folder owner-only and opens it in the shell.
  [[nodiscard]] virtual Ticket OpenLogFolder(std::uint64_t generation, BusyGuard busy,
                                             Completion<void> done) = 0;
  // Busy, I/O pool: writes the diagnostics zip to the settings folder; delivers its path.
  [[nodiscard]] virtual Ticket SaveDiagnostics(std::uint64_t generation, BusyGuard busy,
                                               Completion<std::wstring> done) = 0;
};

}  // namespace qi::services
