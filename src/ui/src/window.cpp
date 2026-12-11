#include "qi/ui/window.h"

#include <windows.h>

#include <bit>
#include <cstddef>
#include <set>
#include <string>

#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

constexpr int kBaseDpi = 96;

}  // namespace

Window::~Window() {
  if (hwnd_ != nullptr) {
    // The derived object is gone: the window's last messages go to DefWindowProcW.
    SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
    static_cast<void>(DestroyWindow(hwnd_));
  }
}

bool Window::Create(const wchar_t* class_name, DWORD ex_style, DWORD style,
                    const std::wstring& title, HWND parent, const RECT& rect) {
  // Registration happens on the UI thread only, so the set needs no lock.
  static std::set<std::wstring> registered;
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  if (!registered.contains(class_name)) {
    const WNDCLASSEXW window_class{.cbSize = sizeof(WNDCLASSEXW),
                                   .style = CS_DBLCLKS,
                                   .lpfnWndProc = &detail::WindowProcedure,
                                   .cbClsExtra = 0,
                                   .cbWndExtra = 0,
                                   .hInstance = instance,
                                   .hIcon = nullptr,
                                   .hCursor = LoadCursorW(nullptr, IDC_ARROW),
                                   .hbrBackground = nullptr,
                                   .lpszMenuName = nullptr,
                                   .lpszClassName = class_name,
                                   .hIconSm = nullptr};
    if (RegisterClassExW(&window_class) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
      return false;
    }
    registered.emplace(class_name);
  }
  return CreateWindowExW(ex_style, class_name, title.c_str(), style, rect.left, rect.top,
                         rect.right - rect.left, rect.bottom - rect.top, parent, nullptr, instance,
                         this) != nullptr;
}

void Window::ShowTopLevel(int command) {
  if (shown_) {
    static_cast<void>(ShowWindow(hwnd_, command));
    return;
  }
  shown_ = true;
  const std::size_t mark = dispatcher_->ShowStarted();
  static_cast<void>(ShowWindow(hwnd_, command));
  dispatcher_->ShowEnded(mark);
}

void Window::NoteFocus() noexcept {
  if (const HWND focus = GetFocus(); focus != nullptr && IsChild(hwnd_, focus) != FALSE) {
    focus_ = focus;
  }
}

bool Window::RestoreFocus() noexcept {
  if (focus_ == nullptr || IsChild(hwnd_, focus_) == FALSE) {
    return false;
  }
  // Not IsWindowVisible: a window is activated before its own WS_VISIBLE is set.
  for (HWND window = focus_; window != nullptr && window != hwnd_;
       window = GetAncestor(window, GA_PARENT)) {
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    if ((style & WS_VISIBLE) == 0 || (style & WS_DISABLED) != 0) {
      return false;
    }
  }
  static_cast<void>(SetFocus(focus_));
  return GetFocus() == focus_;
}

bool Window::OnActivate(WPARAM wparam) noexcept {
  constexpr unsigned kLowWordMask = 0xFFFF;
  constexpr unsigned kHighWordShift = 16;
  const auto state = static_cast<unsigned>(wparam & kLowWordMask);
  const bool minimized = ((wparam >> kHighWordShift) & kLowWordMask) != 0;
  if (state == WA_INACTIVE) {
    NoteFocus();
    return false;
  }
  return !minimized && RestoreFocus();
}

namespace detail {

LRESULT WindowProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_NCCREATE) {
    const auto* create = std::bit_cast<const CREATESTRUCTW*>(lparam);
    auto* self = static_cast<Window*>(create->lpCreateParams);
    self->hwnd_ = hwnd;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, std::bit_cast<LONG_PTR>(self));
  }
  auto* self = std::bit_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (self == nullptr) {
    return DefWindowProcW(hwnd, message, wparam, lparam);
  }
  const bool last = message == WM_NCDESTROY;
  if (last) {
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
  }
  const ShowMessageTask timed(*self->dispatcher_);
  LRESULT result = 0;
  try {
    result = self->Handle(message, wparam, lparam);
  } catch (...) {
    // A throw must not cross user32's callback: the message gets its default handling.
    self->dispatcher_->Failed(L"window message");
    result = DefWindowProcW(hwnd, message, wparam, lparam);
  }
  if (last) {
    self->hwnd_ = nullptr;
  }
  return result;
}

}  // namespace detail

int Scale(HWND window, int value) noexcept {
  return MulDiv(value, static_cast<int>(GetDpiForWindow(window)), kBaseDpi);
}

}  // namespace qi::ui
