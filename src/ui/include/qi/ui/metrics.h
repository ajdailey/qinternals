#pragma once

#include <wil/resource.h>
#include <windows.h>

namespace qi::ui {

// A window's fonts and spacing at its DPI: the system message font and its bold form, the text
// height, the gap (half the text height) between controls, a row (a single-line edit's natural
// height) and the small icon side. Layouts are in multiples of these, so DPI scales every row.
struct Metrics {
  UINT dpi = 0;
  wil::unique_hfont font;
  wil::unique_hfont bold;
  int text = 0;
  int gap = 0;
  int row = 0;
  int icon = 0;

  // At the window's DPI.
  [[nodiscard]] static Metrics For(HWND window);
  // At `dpi`: WM_DPICHANGED carries the window's new DPI.
  [[nodiscard]] static Metrics For(HWND window, UINT dpi);
};

// Sets `font` on every child of `window`.
void SetChildFonts(HWND window, HFONT font);

// Measures a text in the system's menu and message fonts at the system DPI, so GDI's text code has
// both fonts loaded (its caches are the process's: assumed) before the window's menu bar measures
// its items. Blocks for the font files: call it from a worker.
void LoadFontCaches();

}  // namespace qi::ui
