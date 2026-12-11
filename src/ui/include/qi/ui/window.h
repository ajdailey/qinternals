#pragma once

#include <windows.h>

#include <bit>
#include <cstdint>
#include <string>

namespace qi::ui {

class Window;
class Win32Dispatcher;

namespace detail {
// The window procedure of every Window.
// No CALLBACK: x64 and ARM64 have one calling convention, and Semgrep's C++ parser stops at
// CALLBACK in some definitions.
LRESULT WindowProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
}  // namespace detail

// A resource name from its id (MAKEINTRESOURCEW without the cast).
[[nodiscard]] inline LPCWSTR ResourceName(int id) noexcept {
  return std::bit_cast<LPCWSTR>(static_cast<std::uintptr_t>(static_cast<std::uint16_t>(id)));
}

// MAKELPARAM(low, high): each value's low 16 bits, packed in the LPARAM's type.
[[nodiscard]] inline LPARAM MakeLParam(int low, int high) noexcept {
  constexpr int kHighWordShift = 16;
  return static_cast<LPARAM>(
      (static_cast<std::uintptr_t>(static_cast<std::uint16_t>(high)) << kHighWordShift) |
      static_cast<std::uintptr_t>(static_cast<std::uint16_t>(low)));
}

// A window of a QInternals class: the procedure routes each message to Handle on the object
// passed to Create, from WM_NCCREATE until WM_NCDESTROY, after which hwnd() is null; inside a
// first show each message is one UI task (ShowMessageTask). An exception
// out of Handle is logged at ERROR (Win32Dispatcher::Failed) and the message goes to
// DefWindowProcW. Confined to the UI thread. A window still open when the object is destroyed is
// destroyed with its last messages going to DefWindowProcW; a derived class that handles WM_DESTROY
// destroys its window in its own destructor.
class Window {
 public:
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
  Window(Window&&) = delete;
  Window& operator=(Window&&) = delete;
  virtual ~Window();

  [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }

 protected:
  // `dispatcher` outlives the window.
  explicit Window(Win32Dispatcher& dispatcher) noexcept : dispatcher_(&dispatcher) {}

  // Registers `class_name` once per process (CS_DBLCLKS, the arrow cursor, no background) and
  // creates the window. False when CreateWindowExW fails.
  [[nodiscard]] bool Create(const wchar_t* class_name, DWORD ex_style, DWORD style,
                            const std::wstring& title, HWND parent, const RECT& rect);
  // The window's messages; DefWindowProcW for what it leaves.
  virtual LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) = 0;
  // ShowWindow(`command`) on a top-level window. The window's first call is reported to
  // Win32Dispatcher (ShowStarted, ShowEnded), so the UI task running leaves it out of its counted
  // time, less the messages QInternals' procedures handle inside it: the first show creates the
  // window's DWM redirection bitmap, whose GPU allocation can wait hundreds of milliseconds
  // outside the program's control. Later calls count.
  void ShowTopLevel(int command);
  // Notes the child window that has the focus as the one RestoreFocus gives it back to; the note
  // stays when none has it.
  void NoteFocus() noexcept;
  // Notes `child`, which need not have the focus yet.
  void NoteFocus(HWND child) noexcept { focus_ = child; }
  // Gives the noted window the focus. False when it did not take it: it is gone, or it or a parent
  // of it below this window is hidden or disabled. The note stays.
  [[nodiscard]] bool RestoreFocus() noexcept;
  // A top-level window's WM_ACTIVATE: NoteFocus when the window is deactivated, RestoreFocus when
  // it is activated. False leaves the message to DefWindowProcW, which gives an activated window
  // the focus itself, where its controls get no key.
  [[nodiscard]] bool OnActivate(WPARAM wparam) noexcept;

 private:
  friend LRESULT detail::WindowProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

  Win32Dispatcher* dispatcher_;
  HWND hwnd_ = nullptr;
  HWND focus_ = nullptr;  // The noted window; used only while it is a child of this one.
  bool shown_ = false;
};

// The window's DPI scale of `value` logical pixels (96 DPI).
[[nodiscard]] int Scale(HWND window, int value) noexcept;

}  // namespace qi::ui
