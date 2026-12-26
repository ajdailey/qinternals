#pragma once

#include <string>
#include <string_view>

#include "qi/native/console_output.h"

namespace qi::app {

inline constexpr int kExitOk = 0;
inline constexpr int kExitFailure = 1;
inline constexpr std::wstring_view kComponent = L"qi";

// Printed when the string table cannot supply a string, so it is not a resource.
inline constexpr std::wstring_view kStringMissing = L"qi: cannot read a string resource: ";

// Writes text and CRLF to stdout or stderr.
[[nodiscard]] inline bool WriteLine(native::StandardStream stream, std::wstring text) {
  text.append(L"\r\n");
  return native::WriteStandard(stream, text);
}

}  // namespace qi::app
