#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <utility>

#include "qi/native/console_output.h"

namespace qi::app {

inline constexpr int kExitOk = 0;
inline constexpr int kExitFailure = 1;
inline constexpr std::wstring_view kComponent = L"qi";

// Printed when the string table cannot supply a string, so it is not a resource.
inline constexpr std::wstring_view kStringMissing = L"qi: cannot read a string resource: ";

// Writes a line of text to stdout or stderr.
[[nodiscard]] inline bool WriteLine(native::StandardStream stream, std::wstring text) {
  return native::WriteStandardLine(stream, std::move(text), native::LineKind::kText);
}

// Writes the rows of a command to stdout, as CSV or as text.
[[nodiscard]] inline std::function<bool(std::wstring)> RowWriter(bool csv) {
  return [kind = csv ? native::LineKind::kCsv : native::LineKind::kText](std::wstring line) {
    return native::WriteStandardLine(native::StandardStream::kOutput, std::move(line), kind);
  };
}

// Writes the messages of a command to stderr.
[[nodiscard]] inline std::function<bool(std::wstring)> MessageWriter() {
  return
      [](std::wstring line) { return WriteLine(native::StandardStream::kError, std::move(line)); };
}

}  // namespace qi::app
