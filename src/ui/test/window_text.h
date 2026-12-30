#pragma once

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <string>

namespace qi::ui::test {

// A window's or a control's text.
[[nodiscard]] inline std::wstring TextOf(HWND window) {
  std::wstring text(static_cast<std::size_t>(GetWindowTextLengthW(window)) + 1, L'\0');
  text.resize(static_cast<std::size_t>(
      std::max(GetWindowTextW(window, text.data(), static_cast<int>(text.size())), 0)));
  return text;
}

}  // namespace qi::ui::test
