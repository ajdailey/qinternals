#pragma once

#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {

// How long the busy cursor shows after launch.
inline constexpr std::chrono::milliseconds kLaunchHold{1000};

// The busy cursor of the main window and every window it owns: IDC_APPSTARTING while the
// controllers' busy count is above zero or the launch hold runs, the arrow otherwise; the
// windows stay interactive. Each QInternals window answers WM_SETCURSOR through OnSetCursor, so a
// window that opens while busy shows it at once. Confined to the UI thread.
class BusyCursor {
 public:
  explicit BusyCursor(Win32Dispatcher& dispatcher) : dispatcher_(&dispatcher) {}
  BusyCursor(const BusyCursor&) = delete;
  BusyCursor& operator=(const BusyCursor&) = delete;
  BusyCursor(BusyCursor&&) = delete;
  BusyCursor& operator=(BusyCursor&&) = delete;
  // Cancels the holds' timers.
  ~BusyCursor();

  // The controllers' summed busy count; refreshes the cursor when busy changes.
  void SetCount(std::size_t count);
  // Shows the busy cursor for `duration` on a UI timer, whatever the count.
  void Hold(std::chrono::milliseconds duration);
  [[nodiscard]] bool busy() const noexcept { return count_ > 0 || holds_ > 0; }

  // A window's WM_SETCURSOR: sets IDC_APPSTARTING while busy over a client area, and over a
  // window a modal disabled while the pointer moves, and returns true; false leaves the message
  // to DefWindowProcW.
  [[nodiscard]] bool OnSetCursor(LPARAM lparam) const;

 private:
  // Sends WM_SETCURSOR to the window under the pointer when it belongs to this thread.
  static void Refresh();

  Win32Dispatcher* dispatcher_;
  std::size_t count_ = 0;
  int holds_ = 0;
  std::vector<std::uintptr_t> timers_;
};

}  // namespace qi::ui
