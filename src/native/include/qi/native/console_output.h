#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace qi::native {

enum class StandardStream : std::uint8_t { kOutput, kError };

// Writes `text` to the process's standard output or error: WriteConsoleW on a console, UTF-8
// bytes on a file or pipe, with U+FFFD for each unpaired surrogate. Empty text succeeds without a
// write. False when the stream is absent, or a write fails or writes nothing.
[[nodiscard]] bool WriteStandard(StandardStream stream, std::wstring_view text);

// What a line of output is for.
enum class LineKind : std::uint8_t {
  kText,  // To be read: its hidden characters are marks (VisibleText), wherever it goes.
  kCsv,   // For a program: exact in a file or pipe, as kText on a console.
};

// `line` as WriteStandardLine writes it to a console or elsewhere, without the line end.
[[nodiscard]] std::wstring StandardLine(std::wstring line, LineKind kind, bool console);

// Writes `line` and CR LF as WriteStandard does. A line that holds a name or text QInternals did
// not choose goes through here.
[[nodiscard]] bool WriteStandardLine(StandardStream stream, std::wstring line, LineKind kind);

}  // namespace qi::native
