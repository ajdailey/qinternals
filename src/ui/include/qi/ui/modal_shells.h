#pragma once

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

#include "qi/ui/win32_dispatcher.h"
#include "qi/workers/dispatcher.h"

namespace qi::ui {

// A window and its owners, up to the top: Contains is true for the window and every window
// that owns it, through any number of owners.
class OwnerChain {
 public:
  explicit OwnerChain(HWND window) noexcept : window_(window) {}
  [[nodiscard]] bool Contains(HWND owner) const noexcept;

 private:
  HWND window_;
};

// Milliseconds between checks while a wait is blocked.
inline constexpr std::chrono::milliseconds kModalRecheck{250};

// The program's open modal dialogs and the waits for them. On Win32 a modal disables its owner
// while it shows; a modal the user cannot reach (hidden, minimized, behind a window it does not
// own) leaves every window it disabled ignoring input. Every modal opens owned by Owner of the
// window the user acted in, and registers here (Opened, Closed); a window or modal that opens
// without a user action in its window waits in WhenClear, one about the result of a user action
// in WhenReachable. Confined to the UI thread.
class ModalShells {
 public:
  explicit ModalShells(Win32Dispatcher& dispatcher) : dispatcher_(&dispatcher) {}
  ModalShells(const ModalShells&) = delete;
  ModalShells& operator=(const ModalShells&) = delete;
  ModalShells(ModalShells&&) = delete;
  ModalShells& operator=(ModalShells&&) = delete;
  // Drops the waits still blocked.
  ~ModalShells();

  void Opened(HWND modal);
  void Closed(HWND modal) noexcept;

  // The innermost visible, not minimized modal `window` owns, through any number of owners;
  // `window` itself when none shows.
  [[nodiscard]] HWND Owner(HWND window) const;
  // True while a registered modal is visible.
  [[nodiscard]] bool Shown() const;
  // The registered modals, in the order they opened.
  [[nodiscard]] const std::vector<HWND>& registered() const noexcept { return modals_; }

  // Runs `task` once no modal shows: at once, or from a check every kModalRecheck.
  void WhenClear(workers::DispatchTask task);
  // Runs `task` once `window` is not minimized and no modal shows except those `window` owns (a
  // modal the task opens goes over them, through Owner). A destroyed window runs it at once.
  void WhenReachable(HWND window, workers::DispatchTask task);

 private:
  [[nodiscard]] bool Blocked(HWND window, bool own_modals) const;
  void Await(HWND window, bool own_modals, std::shared_ptr<workers::DispatchTask> task);

  Win32Dispatcher* dispatcher_;
  std::vector<HWND> modals_;
  std::vector<std::uintptr_t> rechecks_;  // Timers of blocked waits.
};

}  // namespace qi::ui
