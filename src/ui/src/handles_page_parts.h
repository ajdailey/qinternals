#pragma once

// The Handles tab page's control helpers, shared by the handles_page*.cpp files.

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <string>

namespace qi::ui::detail {

inline constexpr int kPercent = 100;  // The progress bar's range.

[[nodiscard]] inline std::wstring WindowText(HWND window) {
  const int length = GetWindowTextLengthW(window);
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  const int read = GetWindowTextW(window, text.data(), length + 1);
  text.resize(static_cast<std::size_t>(std::max(read, 0)));
  return text;
}

inline void SetText(HWND window, const std::wstring& text) {
  if (WindowText(window) != text) {
    static_cast<void>(SetWindowTextW(window, text.c_str()));
  }
}

[[nodiscard]] inline bool Checked(HWND button) {
  return SendMessageW(button, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

inline void SetChecked(HWND button, bool checked) {
  if (Checked(button) != checked) {
    static_cast<void>(SendMessageW(button, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0));
  }
}

}  // namespace qi::ui::detail
