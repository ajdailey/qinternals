#pragma once

#include <windows.h>

#include <string_view>

namespace qi::native {

// The one argument of a program started as its symbol helper.
inline constexpr std::wstring_view kSymbolHelperArgument = L"--symbol-helper";

// Whether `command_line`, as GetCommandLineW gives it, is a program and kSymbolHelperArgument
// alone.
[[nodiscard]] bool AsksForSymbolHelper(std::wstring_view command_line) noexcept;

struct HelperPipes {
  HANDLE requests = nullptr;
  HANDLE replies = nullptr;
};

// Answers the requests from `requests` on `replies`, one at a time, until the first closes: 0.
// kHelperBadRequestExitCode for a request out of range, kHelperNoMemoryExitCode when memory runs
// out.
[[nodiscard]] int ServeSymbolRequests(const HelperPipes& pipes);

}  // namespace qi::native
