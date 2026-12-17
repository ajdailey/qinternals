#pragma once

#include <algorithm>
#include <string>

namespace qi::enrich::detail {

// `text` with each control character a space: a signer or a version resource can hold line breaks
// and terminal escapes, and its author chose them.
[[nodiscard]] inline std::wstring OneLine(std::wstring text) {
  constexpr wchar_t kFirstPrintable = 0x20;
  constexpr wchar_t kDelete = 0x7F;
  constexpr wchar_t kLastControl = 0x9F;
  std::ranges::replace_if(
      text, [](wchar_t c) { return c < kFirstPrintable || (c >= kDelete && c <= kLastControl); },
      L' ');
  return text;
}

}  // namespace qi::enrich::detail
