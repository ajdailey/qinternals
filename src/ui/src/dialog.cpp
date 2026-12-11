#include "qi/ui/dialog.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <initializer_list>
#include <ranges>
#include <string>

#include "qi/ui/metrics.h"
#include "qi/ui/window.h"

namespace qi::ui {
namespace {

constexpr const wchar_t* kDialogClass = L"QInternalsDialog";
constexpr int kButtonMinimum = 88;  // Logical pixels: the shortest button.
constexpr int kButtonPadding = 3;   // Gaps beside a button's text.
constexpr std::size_t kButtonText = 64;
constexpr unsigned kLowWordMask = 0xFFFF;
constexpr unsigned kHighWordShift = 16;

[[nodiscard]] int ButtonWidth(HWND button, const Metrics& metrics) {
  std::wstring text(kButtonText, L'\0');
  const int length = GetWindowTextW(button, text.data(), static_cast<int>(text.size()));
  text.resize(static_cast<std::size_t>(std::max(length, 0)));
  SIZE extent{};
  const wil::unique_hdc_window dc = wil::GetDC(button);
  if (dc) {
    const auto selected = wil::SelectObject(dc.get(), metrics.font.get());
    static_cast<void>(
        GetTextExtentPoint32W(dc.get(), text.c_str(), static_cast<int>(text.size()), &extent));
  }
  return std::max(static_cast<int>(extent.cx) + (2 * kButtonPadding * metrics.gap),
                  MulDiv(kButtonMinimum, static_cast<int>(metrics.dpi), USER_DEFAULT_SCREEN_DPI));
}

}  // namespace

Dialog::~Dialog() {
  if (!closed_ && hwnd() != nullptr) {
    ReleaseOwner();
  }
}

bool Dialog::Open(HWND owner, const std::wstring& title, SIZE size, bool modal, bool resizable) {
  owner_ = owner;
  modal_ = modal;
  DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
  if (resizable) {
    // A minimized modal would leave its disabled owner unreachable.
    style |= WS_THICKFRAME | WS_MAXIMIZEBOX | (modal ? 0 : WS_MINIMIZEBOX);
  }
  if (!Create(kDialogClass, WS_EX_CONTROLPARENT | (resizable ? 0 : WS_EX_DLGMODALFRAME), style,
              title, owner, RECT{})) {
    return false;
  }
  // A throw before the show destroys the hidden window: no hidden dialog is left behind.
  auto unopened = wil::scope_exit([this]() noexcept { static_cast<void>(DestroyWindow(hwnd())); });
  metrics_ = Metrics::For(hwnd());
  // The owner's icons, which the dialog shows in its title bar, Alt+Tab and the taskbar.
  for (const WPARAM kind : {ICON_SMALL, ICON_BIG}) {
    const LRESULT icon = SendMessageW(owner, WM_GETICON, kind, 0);
    static_cast<void>(SendMessageW(hwnd(), WM_SETICON, kind, icon));
  }
  OnCreate();
  // Shown while another program is active, the dialog gets WM_ACTIVATE only later.
  NoteFocus();
  SetChildFonts(hwnd(), metrics_.font.get());
  RECT frame{.left = 0,
             .top = 0,
             .right = MulDiv(size.cx, static_cast<int>(metrics_.dpi), USER_DEFAULT_SCREEN_DPI),
             .bottom = MulDiv(size.cy, static_cast<int>(metrics_.dpi), USER_DEFAULT_SCREEN_DPI)};
  static_cast<void>(AdjustWindowRectExForDpi(
      &frame, style, FALSE, static_cast<DWORD>(GetWindowLongPtrW(hwnd(), GWL_EXSTYLE)),
      metrics_.dpi));
  RECT around{};
  static_cast<void>(GetWindowRect(owner, &around));
  const int width = frame.right - frame.left;
  const int height = frame.bottom - frame.top;
  const int x = around.left + (((around.right - around.left) - width) / 2);
  const int y = around.top + (((around.bottom - around.top) - height) / 2);
  static_cast<void>(
      SetWindowPos(hwnd(), nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE));
  context_.theme->Apply(hwnd());
  if (modal_) {
    context_.modals->Opened(hwnd());
    static_cast<void>(EnableWindow(owner, FALSE));
  }
  unopened.release();
  ShowTopLevel(SW_SHOW);
  return true;
}

void Dialog::Close() {
  if (closed_ || hwnd() == nullptr) {
    return;
  }
  {
    // A throw from OnClosing still closes the dialog: WM_DESTROY then runs OnClosed.
    auto unclosed = wil::scope_exit([this]() noexcept {
      ReleaseOwner();
      static_cast<void>(DestroyWindow(hwnd()));
    });
    OnClosing();
    unclosed.release();
  }
  closed_ = true;
  ReleaseOwner();
  static_cast<void>(DestroyWindow(hwnd()));
  OnClosed();
}

void Dialog::ReleaseOwner() noexcept {
  if (modal_) {
    context_.modals->Closed(hwnd());
    static_cast<void>(EnableWindow(owner_, TRUE));
  }
}

void Dialog::ApplyTheme() {
  if (hwnd() != nullptr) {
    context_.theme->Apply(hwnd());
    OnThemeChanged();
  }
}

HWND Dialog::AddControl(const wchar_t* window_class, const std::wstring& text, DWORD style, int id,
                        DWORD ex_style) {
  return CreateWindowExW(ex_style, window_class, text.c_str(), WS_CHILD | WS_VISIBLE | style, 0, 0,
                         0, 0, hwnd(), std::bit_cast<HMENU>(static_cast<std::intptr_t>(id)),
                         GetModuleHandleW(nullptr), nullptr);
}

int Dialog::LayoutButtons(const RECT& client, std::initializer_list<HWND> buttons) {
  const int margin = 2 * metrics_.gap;
  const int top = client.bottom - margin - metrics_.row;
  int right = client.right - margin;
  for (HWND button : std::ranges::reverse_view(buttons)) {
    const int width = ButtonWidth(button, metrics_);
    static_cast<void>(MoveWindow(button, right - width, top, width, metrics_.row, TRUE));
    right -= width + metrics_.gap;
  }
  return top;
}

void Dialog::Relayout() {
  RECT client{};
  static_cast<void>(GetClientRect(hwnd(), &client));
  Layout(client);
}

LRESULT Dialog::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_SIZE: {
      const UiTask timed(*context_.dispatcher, L"dialog WM_SIZE");
      Relayout();
      return 0;
    }
    case WM_DPICHANGED: {
      const UiTask timed(*context_.dispatcher, L"dialog WM_DPICHANGED");
      metrics_ = Metrics::For(hwnd());
      SetChildFonts(hwnd(), metrics_.font.get());
      const auto* suggested = std::bit_cast<const RECT*>(lparam);
      static_cast<void>(SetWindowPos(
          hwnd(), nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
          suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE));
      Relayout();
      return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORDLG: {
      const auto reply = context_.theme->ControlColor(message, std::bit_cast<HDC>(wparam),
                                                      std::bit_cast<HWND>(lparam));
      return reply ? *reply : DefWindowProcW(hwnd(), message, wparam, lparam);
    }
    case WM_ERASEBKGND: {
      RECT client{};
      static_cast<void>(GetClientRect(hwnd(), &client));
      static_cast<void>(
          FillRect(std::bit_cast<HDC>(wparam), &client, context_.theme->window_brush()));
      return 1;
    }
    case WM_ACTIVATE:
      if (OnActivate(wparam)) {
        return 0;
      }
      break;
    case WM_SETCURSOR:
      if (context_.busy->OnSetCursor(lparam)) {
        return TRUE;
      }
      break;
    case WM_COMMAND: {
      const UiTask timed(*context_.dispatcher, L"dialog WM_COMMAND");
      const auto id = static_cast<int>(wparam & kLowWordMask);
      const auto code = static_cast<int>((wparam >> kHighWordShift) & kLowWordMask);
      if (!OnCommand(id, code) && (id == IDOK || id == IDCANCEL)) {
        Close();
      }
      return 0;
    }
    case WM_NOTIFY: {
      const UiTask timed(*context_.dispatcher, L"dialog WM_NOTIFY");
      return OnNotify(lparam);
    }
    case WM_CLOSE:
      Close();
      return 0;
    case WM_DESTROY:
      // Destroyed without Close (OnClosing threw, Open threw, or the owner was destroyed): the
      // owner is released and OnClosed runs as Close would.
      if (!closed_) {
        closed_ = true;
        ReleaseOwner();
        OnClosed();
      }
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd(), message, wparam, lparam);
}

bool CopyText(HWND window, const std::wstring& text) {
  if (OpenClipboard(window) == 0) {
    return false;
  }
  const auto close = wil::scope_exit([]() noexcept { static_cast<void>(CloseClipboard()); });
  static_cast<void>(EmptyClipboard());
  const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  wil::unique_hglobal memory(GlobalAlloc(GMEM_MOVEABLE, bytes));
  if (!memory) {
    return false;
  }
  {
    void* locked = GlobalLock(memory.get());
    if (locked == nullptr) {
      return false;
    }
    std::memcpy(locked, text.c_str(), bytes);
    static_cast<void>(GlobalUnlock(memory.get()));
  }
  if (SetClipboardData(CF_UNICODETEXT, memory.get()) == nullptr) {
    return false;
  }
  static_cast<void>(memory.release());  // The clipboard owns it now.
  return true;
}

}  // namespace qi::ui
