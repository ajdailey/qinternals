#include "qi/log/command_line.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/file_extension.h"
#include "qi/log/line_format.h"

namespace qi::log {

std::wstring JoinArguments(std::span<const std::wstring> arguments) {
  std::wstring line;
  for (const std::wstring& argument : arguments) {
    if (!line.empty()) {
      line.push_back(L' ');
    }
    if (!argument.empty() && argument.find_first_of(L" \t\"") == std::wstring::npos) {
      line.append(argument);
      continue;
    }
    line.push_back(L'"');
    std::size_t slashes = 0;
    for (const wchar_t c : argument) {
      if (c == L'"') {
        line.append(slashes + 1, L'\\');  // Doubles the run before a quote, and escapes it.
      }
      slashes = c == L'\\' ? slashes + 1 : 0;
      line.push_back(c);
    }
    line.append(slashes, L'\\').push_back(L'"');
  }
  return line;
}

namespace {

[[nodiscard]] UsageError Unknown(std::wstring_view argument) {
  return UsageError{.problem = UsageProblem::kUnknownArgument, .argument = std::wstring(argument)};
}

// One argument after "handles" at `it`, which may take the next as its value. False when it is
// not one of the command's.
[[nodiscard]] std::expected<bool, UsageError> ParseHandlesArgument(
    std::span<const std::wstring_view>::iterator& it,
    std::span<const std::wstring_view>::iterator end, HandlesArguments& handles) {
  const std::wstring_view argument = *it;
  const auto value = [&it, end, argument](std::wstring& into) -> std::expected<bool, UsageError> {
    if (std::next(it) == end) {
      return std::unexpected(
          UsageError{.problem = UsageProblem::kMissingValue, .argument = std::wstring(argument)});
    }
    into = *++it;
    return true;
  };
  if (argument == L"-r") {
    handles.regex = true;
  } else if (argument == L"-a") {
    handles.unnamed = true;
  } else if (argument == L"-n") {
    handles.nt_paths = true;
  } else if (argument == L"-v") {
    handles.csv = true;
  } else if (argument == L"-p") {
    return value(handles.process);
  } else if (argument == L"-t") {
    return value(handles.type);
  } else if (argument == L"--" && handles.pattern.empty()) {
    return value(handles.pattern);  // A pattern that starts with '-'.
  } else if (!argument.starts_with(L'-') && handles.pattern.empty() && !argument.empty()) {
    handles.pattern = argument;
  } else {
    return false;
  }
  return true;
}

// One argument after "modules" at `it`, as ParseHandlesArgument.
[[nodiscard]] std::expected<bool, UsageError> ParseModulesArgument(
    std::span<const std::wstring_view>::iterator& it,
    std::span<const std::wstring_view>::iterator end, ModulesArguments& modules) {
  const std::wstring_view argument = *it;
  if (argument == L"-r") {
    modules.regex = true;
  } else if (argument == L"-n") {
    modules.nt_paths = true;
  } else if (argument == L"-v") {
    modules.csv = true;
  } else if (argument == L"-s") {
    modules.signatures = true;
  } else if (argument == L"-u") {
    modules.signatures = true;
    modules.unverified = true;
  } else if (argument == L"-c") {
    modules.cache_only = true;
  } else if (argument == L"-p" || (argument == L"--" && modules.pattern.empty())) {
    if (std::next(it) == end) {
      return std::unexpected(
          UsageError{.problem = UsageProblem::kMissingValue, .argument = std::wstring(argument)});
    }
    (argument == L"-p" ? modules.process : modules.pattern) = *++it;
  } else if (!argument.starts_with(L'-') && modules.pattern.empty() && !argument.empty()) {
    modules.pattern = argument;
  } else {
    return false;
  }
  return true;
}

// One argument after "network" at `it`, as ParseHandlesArgument. The command takes no pattern.
[[nodiscard]] std::expected<bool, UsageError> ParseNetworkArgument(
    std::span<const std::wstring_view>::iterator& it,
    std::span<const std::wstring_view>::iterator end, NetworkArguments& network) {
  const std::wstring_view argument = *it;
  if (argument == L"-n") {
    network.numeric = true;
  } else if (argument == L"-v") {
    network.csv = true;
  } else if (argument == L"-p") {
    if (std::next(it) == end) {
      return std::unexpected(
          UsageError{.problem = UsageProblem::kMissingValue, .argument = std::wstring(argument)});
    }
    network.process = *++it;
  } else {
    return false;
  }
  return true;
}

// The whole decimal number `text`, from 1; nullopt for anything else.
[[nodiscard]] std::optional<std::uint32_t> SecondsOf(std::wstring_view text) {
  constexpr std::uint64_t kTen = 10;
  std::uint64_t value = 0;
  for (const wchar_t c : text) {
    if (c < L'0' || c > L'9') {
      return std::nullopt;
    }
    value = value * kTen + static_cast<std::uint64_t>(c - L'0');
    if (value > std::numeric_limits<std::uint32_t>::max()) {
      return std::nullopt;
    }
  }
  return value == 0 ? std::nullopt : std::optional(static_cast<std::uint32_t>(value));
}

constexpr std::wstring_view kCsv = L".csv";
constexpr std::wstring_view kQic = L".qic";

// One argument after "capture" at `it`, as ParseHandlesArgument. The command takes no pattern.
[[nodiscard]] std::expected<bool, UsageError> ParseCaptureArgument(
    std::span<const std::wstring_view>::iterator& it,
    std::span<const std::wstring_view>::iterator end, CaptureArguments& capture) {
  const std::wstring_view argument = *it;
  if (argument == L"--costly") {
    capture.costly = true;
    return true;
  }
  if (argument == L"--no-stacks") {
    capture.no_stacks = true;
    return true;
  }
  if (argument != L"-o" && argument != L"--seconds" && argument != L"--load") {
    return false;
  }
  if (std::next(it) == end) {
    return std::unexpected(
        UsageError{.problem = UsageProblem::kMissingValue, .argument = std::wstring(argument)});
  }
  const std::wstring_view value = *++it;
  if (argument == L"-o") {
    if (!HasExtension(value, kCsv) && !HasExtension(value, kQic)) {
      return std::unexpected(
          UsageError{.problem = UsageProblem::kNotOutput, .argument = std::wstring(value)});
    }
    capture.output = value;
    return true;
  }
  if (argument == L"--load") {
    if (!HasExtension(value, kQic)) {
      return std::unexpected(
          UsageError{.problem = UsageProblem::kNotQic, .argument = std::wstring(value)});
    }
    capture.load = value;
    return true;
  }
  const std::optional<std::uint32_t> seconds = SecondsOf(value);
  if (!seconds) {
    return std::unexpected(
        UsageError{.problem = UsageProblem::kBadSeconds, .argument = std::wstring(value)});
  }
  capture.seconds = *seconds;
  return true;
}

// Why `capture` cannot have the options it has together; nullopt when it can.
[[nodiscard]] std::optional<UsageError> CaptureConflict(const CaptureArguments& capture) {
  if (capture.load.empty()) {
    return std::nullopt;
  }
  for (const auto& [given, option] :
       {std::pair{capture.seconds != 0, L"--seconds"}, std::pair{capture.costly, L"--costly"},
        std::pair{capture.no_stacks, L"--no-stacks"}}) {
    if (given) {
      return UsageError{.problem = UsageProblem::kNotWithLoad, .argument = option};
    }
  }
  if (!capture.output.empty() && !HasExtension(capture.output, kCsv)) {
    return UsageError{.problem = UsageProblem::kNotCsv, .argument = capture.output};
  }
  return std::nullopt;
}

}  // namespace

std::expected<CommandLine, UsageError> ParseCommandLine(
    std::span<const std::wstring_view> arguments, Program program) {
  CommandLine line;
  for (auto it = arguments.begin(); it != arguments.end(); ++it) {
    const std::wstring_view argument = *it;
    if (argument == L"-d") {
      if (++it == arguments.end()) {
        return std::unexpected(UsageError{.problem = UsageProblem::kMissingLevel});
      }
      const std::wstring_view name = *it;
      line.debug_level = ParseLevel(name);
      if (!line.debug_level) {
        return std::unexpected(
            UsageError{.problem = UsageProblem::kUnknownLevel, .argument = std::wstring(name)});
      }
    } else if (argument == L"-l") {
      line.log_file = true;
    } else if (line.handles) {
      const std::expected<bool, UsageError> parsed =
          ParseHandlesArgument(it, arguments.end(), *line.handles);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      if (!*parsed) {
        return std::unexpected(Unknown(argument));
      }
    } else if (line.modules) {
      const std::expected<bool, UsageError> parsed =
          ParseModulesArgument(it, arguments.end(), *line.modules);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      if (!*parsed) {
        return std::unexpected(Unknown(argument));
      }
    } else if (line.network) {
      const std::expected<bool, UsageError> parsed =
          ParseNetworkArgument(it, arguments.end(), *line.network);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      if (!*parsed) {
        return std::unexpected(Unknown(argument));
      }
    } else if (line.capture) {
      const std::expected<bool, UsageError> parsed =
          ParseCaptureArgument(it, arguments.end(), *line.capture);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      if (!*parsed) {
        return std::unexpected(Unknown(argument));
      }
    } else if (argument == L"--version" && program == Program::kQi) {
      line.version = true;
    } else if (argument == L"handles" && program == Program::kQi && !line.version) {
      line.handles.emplace();
    } else if (argument == L"modules" && program == Program::kQi && !line.version) {
      line.modules.emplace();
    } else if (argument == L"network" && program == Program::kQi && !line.version) {
      line.network.emplace();
    } else if (argument == L"capture" && program == Program::kQi && !line.version) {
      line.capture.emplace();
    } else if (argument == kRestartEventOption && program == Program::kQinternals &&
               std::next(it) != arguments.end()) {
      line.restart_event = *++it;
    } else {
      return std::unexpected(Unknown(argument));
    }
  }
  if (line.capture) {
    if (std::optional<UsageError> conflict = CaptureConflict(*line.capture)) {
      return std::unexpected(*std::move(conflict));
    }
  }
  return line;
}

}  // namespace qi::log
