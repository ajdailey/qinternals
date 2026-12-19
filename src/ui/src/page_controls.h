#pragma once

// The pages' control helpers.

#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <string>
#include <vector>

#include "qi/ui/redraw_pause.h"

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

// `control`'s text's width in its font.
[[nodiscard]] inline int TextWidth(HWND control) {
  const std::wstring text = WindowText(control);
  SIZE size{};
  const wil::unique_hdc_window dc = wil::GetDC(control);
  if (dc) {
    const auto font = std::bit_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
    const auto selected = wil::SelectObject(dc.get(), font);
    static_cast<void>(
        GetTextExtentPoint32W(dc.get(), text.c_str(), static_cast<int>(text.size()), &size));
  }
  return size.cx;
}

[[nodiscard]] inline bool Checked(HWND button) {
  return SendMessageW(button, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

inline void SetChecked(HWND button, bool checked) {
  if (Checked(button) != checked) {
    static_cast<void>(SendMessageW(button, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0));
  }
}

// Makes `items` the items of a drop-down list.
inline void FillCombo(HWND combo, const std::vector<std::wstring>& items) {
  // Each added string lays out the closed drop-down list again while the box draws.
  const RedrawPause pause(combo);
  static_cast<void>(SendMessageW(combo, CB_RESETCONTENT, 0, 0));
  for (const std::wstring& item : items) {
    static_cast<void>(SendMessageW(combo, CB_ADDSTRING, 0, std::bit_cast<LPARAM>(item.c_str())));
  }
}

}  // namespace qi::ui::detail
