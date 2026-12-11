#pragma once

#include <windows.h>

namespace qi::ui {

// Stops the drawing of a child window and its children while the object lives (WM_SETREDRAW): a
// change of several steps scrolls and paints nothing between them. The end invalidates them once,
// frames included. Does nothing to a window without WS_VISIBLE, which WM_SETREDRAW would show.
// Pauses of a window and of one inside it nest. A paused window that moves does not invalidate what
// it uncovers in its parent: the caller does.
class RedrawPause {
 public:
  explicit RedrawPause(HWND window) noexcept;
  RedrawPause(const RedrawPause&) = delete;
  RedrawPause& operator=(const RedrawPause&) = delete;
  RedrawPause(RedrawPause&&) = delete;
  RedrawPause& operator=(RedrawPause&&) = delete;
  ~RedrawPause();

 private:
  HWND window_;  // Null when it does nothing.
};

}  // namespace qi::ui
