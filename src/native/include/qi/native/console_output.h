#pragma once

#include <cstdint>
#include <string_view>

namespace qi::native {

enum class StandardStream : std::uint8_t { kOutput, kError };

// Writes `text` to the process's standard output or error: WriteConsoleW on a console, UTF-8
// bytes on a file or pipe. Empty text succeeds without a write. False when the stream is absent,
// a write fails or writes nothing, or the text is not valid UTF-16.
[[nodiscard]] bool WriteStandard(StandardStream stream, std::wstring_view text);

}  // namespace qi::native
