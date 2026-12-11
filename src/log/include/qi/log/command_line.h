#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "qi/common/log_sink.h"

namespace qi::log {

// The exit code of a run refused for its command line.
inline constexpr int kUsageExitCode = 2;

enum class Program : std::uint8_t { kQi, kQinternals };

struct CommandLine {
  std::optional<LogLevel> debug_level{};  // -d <level>
  bool log_file = false;                  // -l: attach the debug log file for this run.
  bool version = false;                   // --version (qi.exe only)
  // --restart-event <name> (qinternals.exe only): the instance given it sets the event of that name
  // once its window shows (native::SignalRestart). The one it replaces, which passed it, waits for
  // the event and then closes.
  std::wstring restart_event{};
};

enum class UsageProblem : std::uint8_t {
  kUnknownArgument,  // Not an option of this program, or a value where none is taken.
  kMissingLevel,     // -d last, without its level.
  kUnknownLevel,     // -d followed by a word ParseLevel does not know.
};

struct UsageError {
  UsageProblem problem = UsageProblem::kUnknownArgument;
  std::wstring argument{};  // The argument refused; empty for kMissingLevel.
};

inline constexpr std::wstring_view kRestartEventOption = L"--restart-event";

// `arguments` as one command line, quoted so that the C runtime and CommandLineToArgvW split it
// back into them.
[[nodiscard]] std::wstring JoinArguments(std::span<const std::wstring> arguments);

// Parses the arguments after the program name. Both programs take -d <level> and -l; qi.exe
// also takes --version, and qinternals.exe --restart-event <name>, any name. A repeated option
// takes its last value.
[[nodiscard]] std::expected<CommandLine, UsageError> ParseCommandLine(
    std::span<const std::wstring_view> arguments, Program program);

}  // namespace qi::log
