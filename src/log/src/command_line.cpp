#include "qi/log/command_line.h"

#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>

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
    } else if (argument == L"--version" && program == Program::kQi) {
      line.version = true;
    } else if (argument == kRestartEventOption && program == Program::kQinternals &&
               std::next(it) != arguments.end()) {
      line.restart_event = *++it;
    } else {
      return std::unexpected(UsageError{.problem = UsageProblem::kUnknownArgument,
                                        .argument = std::wstring(argument)});
    }
  }
  return line;
}

}  // namespace qi::log
