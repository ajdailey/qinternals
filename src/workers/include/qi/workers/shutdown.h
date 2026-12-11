#pragma once

#include <cstdint>
#include <string_view>

#include "qi/native/console_control.h"

namespace qi::workers {

// What started the shutdown; logged at INFO by the first Workers::Shutdown call.
enum class Trigger : std::uint8_t {
  kWindowClose,
  kFileExit,
  kCtrlC,
  kCtrlBreak,
  kConsoleClose,
  kLogoff,
  kSystemShutdown,
  kEndSession,  // WM_ENDSESSION
  kRunEnd,      // The end of a qi.exe command, or of a qinternals.exe run that opened no window.
  kFatalError,  // main left by an error, or Workers destroyed without a Shutdown call.
};

[[nodiscard]] std::wstring_view TriggerName(Trigger trigger) noexcept;
[[nodiscard]] Trigger TriggerFor(native::ConsoleEvent event) noexcept;

// Shutdown steps a component registers (Workers::AddShutdownStep). Steps 3 (join) and 6 (return
// from main) have no registered steps.
enum class Phase : std::uint8_t {
  kStopNew = 1,       // Disable commands, close dispatchers.
  kCancel = 2,        // Close what a blocked worker waits on: an ETW trace, a pipe.
  kStopSessions = 4,  // Stop the ETW sessions this process started.
  kRelease = 5,       // Release caches and handles; the log closes last.
};

// The exit code of a process whose shutdown left a thread running past the join bound.
inline constexpr std::uint32_t kShutdownIncompleteExitCode = 70;

}  // namespace qi::workers
