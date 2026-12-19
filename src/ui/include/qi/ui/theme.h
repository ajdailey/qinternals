#pragma once

#include <wil/resource.h>
#include <windows.h>

#include <optional>

namespace qi::ui_native {
class DarkMode;
}  // namespace qi::ui_native

namespace qi::ui {

class Win32Dispatcher;

// The colors of one theme. Light reads the system colors; Dark uses fixed ones.
struct Palette {
  bool dark = false;
  COLORREF window = 0;  // Window, dialog and label background.
  COLORREF field = 0;   // Edit and list background.
  COLORREF text = 0;
  COLORREF dim = 0;       // Disabled text.
  COLORREF disabled = 0;  // A disabled push button's text.
  COLORREF line = 0;      // Borders, the tab outlines, the line under the menu bar.
  COLORREF hot = 0;       // A menu bar or toolbar item under the pointer.
  COLORREF selected = 0;  // An open menu bar item, the selected tab.
  COLORREF heat = 0;      // A heatmap cell at the top of its scale.
  // The Network tab's marks: a new, a changed and a closed row's fill. The first and last are the
  // Highlight Colors defaults for a new and an exiting process.
  COLORREF added = 0;
  COLORREF changed = 0;
  COLORREF closed = 0;
};

[[nodiscard]] Palette PaletteFor(bool dark);

// What a painted window's subclass procedure reads: the palette, and the dispatcher that times
// its messages inside a first show (ShowMessageTask) and logs an exception out of it
// (Win32Dispatcher::Failed).
struct Chrome {
  const Palette* palette = nullptr;
  Win32Dispatcher* dispatcher = nullptr;
};

// The theme every QInternals window draws: the palette, its brushes, and the dark-mode
// interfaces (one implementation, chosen at start). Confined to the UI thread; outlives every
// window.
class Theme {
 public:
  // `dark_mode` and `dispatcher` outlive the theme.
  Theme(ui_native::DarkMode& dark_mode, Win32Dispatcher& dispatcher);
  Theme(const Theme&) = delete;
  Theme& operator=(const Theme&) = delete;
  Theme(Theme&&) = delete;
  Theme& operator=(Theme&&) = delete;
  ~Theme() = default;

  // Replaces the palette and its brushes, and sets the side pop-up menus draw from now on. The
  // caller then applies the theme to each window (Apply).
  void Set(bool dark);
  [[nodiscard]] bool dark() const noexcept { return palette_.dark; }
  [[nodiscard]] const Palette& palette() const noexcept { return palette_; }
  [[nodiscard]] HBRUSH window_brush() const noexcept { return window_brush_.get(); }
  [[nodiscard]] HBRUSH field_brush() const noexcept { return field_brush_.get(); }

  // Restyles the top-level window `top` in place: the title bar, the menu bar, every child
  // control by class, the tooltips it owns, then a repaint.
  void Apply(HWND top);
  // Styles every child control of `parent`, a window made after the last Apply, by class.
  void ApplyChildren(HWND parent);
  // The theme of one tooltip made after Apply.
  void ApplyTooltip(HWND tooltip);
  // The WM_CTLCOLOR* reply of a window drawn in this theme; nullopt leaves the light default.
  [[nodiscard]] std::optional<LRESULT> ControlColor(UINT message, HDC dc, HWND control) const;

 private:
  void ApplyControl(HWND control);

  // The subclass data under Dark; null under Light.
  [[nodiscard]] const Chrome* chrome() const noexcept { return palette_.dark ? &chrome_ : nullptr; }

  ui_native::DarkMode* dark_mode_;
  Palette palette_;
  Chrome chrome_;  // Points at palette_.
  wil::unique_hbrush window_brush_;
  wil::unique_hbrush field_brush_;
};

}  // namespace qi::ui
