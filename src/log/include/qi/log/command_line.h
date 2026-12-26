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

// qi handles [-p <pid or name>] [-t <type>] [-r] [-a] [-n] [-v] [[--] <pattern>]: after "--" the
// next argument is the pattern, also when it starts with '-'.
struct HandlesArguments {
  std::wstring pattern{};  // Substring of the name, or a regular expression with -r.
  bool regex = false;      // -r
  std::wstring process{};  // -p: a PID, or a prefix of the process name.
  std::wstring type{};     // -t: one object type.
  bool unnamed = false;    // -a: also handles without a name.
  bool nt_paths = false;   // -n: NT paths instead of drive letters.
  bool csv = false;        // -v: CSV with a header line.

  friend bool operator==(const HandlesArguments&, const HandlesArguments&) = default;
};

// qi modules [-p <pid or name>] [-r] [-n] [-v] [-s] [-u] [-c] [[--] <pattern>], the first four with
// the letters of qi handles.
struct ModulesArguments {
  std::wstring pattern{};   // Substring of the path, or a regular expression with -r.
  bool regex = false;       // -r
  std::wstring process{};   // -p: a PID, or a prefix of the process name.
  bool nt_paths = false;    // -n: NT paths instead of drive letters.
  bool csv = false;         // -v: CSV with a header line.
  bool signatures = false;  // -s, or -u: the signature and version of each row's file.
  bool unverified = false;  // -u: only rows without a verified signature.
  bool cache_only = false;  // -c: with -s, revocation data from the cache, no network request.

  friend bool operator==(const ModulesArguments&, const ModulesArguments&) = default;
};

// qi network [-p <pid or name>] [-n] [-v], -p and -v with the letters of qi handles.
struct NetworkArguments {
  std::wstring process{};  // -p: a PID, or a prefix of the process name.
  bool numeric = false;    // -n: numeric addresses and ports; no name lookup.
  bool csv = false;        // -v: CSV with a header line.

  friend bool operator==(const NetworkArguments&, const NetworkArguments&) = default;
};

// qi capture [-o <file>] [--seconds <n>] [--costly] [--no-stacks], or with --load <file.qic>
// [-o <file.csv>] alone.
struct CaptureArguments {
  std::wstring output{};      // -o: the .csv or .qic file to write; empty prints the counts only.
  std::wstring load{};        // --load: a .qic file to read; empty records.
  std::uint32_t seconds = 0;  // --seconds: how long to record; 0 until Ctrl+C.
  bool costly = false;        // --costly: also volume queries and device I/O control.
  bool no_stacks = false;     // --no-stacks

  friend bool operator==(const CaptureArguments&, const CaptureArguments&) = default;
};

struct CommandLine {
  std::optional<LogLevel> debug_level{};  // -d <level>
  bool log_file = false;                  // -l: attach the debug log file for this run.
  bool version = false;                   // --version (qi.exe only)
  // The handles command and its options (qi.exe only): the arguments after "handles" are its own.
  std::optional<HandlesArguments> handles{};
  // The modules command and its options (qi.exe only).
  std::optional<ModulesArguments> modules{};
  // The network command and its options (qi.exe only).
  std::optional<NetworkArguments> network{};
  // The capture command and its options (qi.exe only).
  std::optional<CaptureArguments> capture{};
  // --restart-event <name> (qinternals.exe only): the instance given it sets the event of that name
  // once its window shows (native::SignalRestart). The one it replaces, which passed it, waits for
  // the event and then closes.
  std::wstring restart_event{};
};

enum class UsageProblem : std::uint8_t {
  kUnknownArgument,  // Not an option of this program, or a value where none is taken.
  kMissingLevel,     // -d last, without its level.
  kUnknownLevel,     // -d followed by a word ParseLevel does not know.
  kMissingValue,     // A command's option last, without its value; `argument` is it.
  kNotOutput,        // capture's -o without the extension .csv or .qic.
  kNotCsv,           // capture's -o with --load, without the extension .csv.
  kNotQic,           // capture's --load without the extension .qic.
  kNotWithLoad,      // An option of a recording with --load; `argument` is the option.
  kBadSeconds,       // --seconds without a whole number from 1.
};

struct UsageError {
  UsageProblem problem = UsageProblem::kUnknownArgument;
  std::wstring argument{};  // The argument refused; empty for kMissingLevel.

  friend bool operator==(const UsageError&, const UsageError&) = default;
};

inline constexpr std::wstring_view kRestartEventOption = L"--restart-event";

// `arguments` as one command line, quoted so that the C runtime and CommandLineToArgvW split it
// back into them.
[[nodiscard]] std::wstring JoinArguments(std::span<const std::wstring> arguments);

// Parses the arguments after the program name. Both programs take -d <level> and -l; qi.exe
// also takes --version, the handles, modules, network or capture command, and qinternals.exe
// --restart-event <name>, any name. After the command come its options, then -d and -l still, and
// for handles and modules one pattern. A repeated option takes its last value.
[[nodiscard]] std::expected<CommandLine, UsageError> ParseCommandLine(
    std::span<const std::wstring_view> arguments, Program program);

}  // namespace qi::log
