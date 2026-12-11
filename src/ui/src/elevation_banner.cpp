#include "qi/ui/elevation_banner.h"

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <utility>

#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

constexpr int kRestartId = 120;
constexpr int kHideId = 121;
constexpr unsigned kLowWordMask = 0xFFFF;
// The buttons' widths, in text heights.
constexpr int kRestartWidth = 12;
constexpr int kHideWidth = 4;

}  // namespace

bool ElevationBanner::Create(HWND parent) {
  // The window's text is its accessible name.
  if (!Window::Create(L"QInternalsBanner", WS_EX_CONTROLPARENT,
                      WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, Text(IDS_BANNER_NAME), parent,
                      RECT{})) {
    return false;
  }
  const auto add = [this](const wchar_t* window_class, int text, DWORD style, int id) {
    return CreateWindowExW(0, window_class, Text(text).c_str(), WS_CHILD | WS_VISIBLE | style, 0, 0,
                           0, 0, hwnd(), std::bit_cast<HMENU>(static_cast<std::intptr_t>(id)),
                           GetModuleHandleW(nullptr), nullptr);
  };
  text_ =
      add(L"STATIC", IDS_BANNER_TEXT, SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS | SS_CENTERIMAGE, -1);
  restart_ = add(L"BUTTON", IDS_BANNER_RESTART, WS_TABSTOP | BS_PUSHBUTTON, kRestartId);
  hide_ = add(L"BUTTON", IDS_BANNER_HIDE, WS_TABSTOP | BS_PUSHBUTTON, kHideId);
  if (text_ != nullptr && restart_ != nullptr && hide_ != nullptr) {
    return true;
  }
  text_ = restart_ = hide_ = nullptr;
  static_cast<void>(DestroyWindow(hwnd()));  // And the controls made.
  return false;
}

void ElevationBanner::SetRestartEnabled(bool enabled) {
  if (!enabled && GetFocus() == restart_) {
    static_cast<void>(SetFocus(hide_));  // The focus moves on, so Tab keeps working.
  }
  static_cast<void>(EnableWindow(restart_, enabled ? TRUE : FALSE));
}

void ElevationBanner::SetMetrics(const Metrics& metrics) {
  text_height_ = metrics.text;
  gap_ = metrics.gap;
  row_ = metrics.row;
  Layout();
}

void ElevationBanner::Layout() {
  RECT client{};
  static_cast<void>(GetClientRect(hwnd(), &client));
  const int top = gap_ / 2;
  int right = client.right - gap_;
  for (const auto& [button, width] :
       {std::pair(hide_, kHideWidth), std::pair(restart_, kRestartWidth)}) {
    const int pixels = width * text_height_;
    static_cast<void>(MoveWindow(button, right - pixels, top, pixels, row_, TRUE));
    right -= pixels + gap_;
  }
  static_cast<void>(MoveWindow(text_, gap_, top, std::max(right - gap_, 0), row_, TRUE));
}

LRESULT ElevationBanner::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_SIZE: {
      const UiTask timed(*context_.dispatcher, L"WM_SIZE");
      if (hide_ != nullptr) {  // Null while the controls are created.
        Layout();
      }
      return 0;
    }
    case WM_COMMAND: {
      const UiTask timed(*context_.dispatcher, L"WM_COMMAND");
      const int id = static_cast<int>(wparam & kLowWordMask);
      if (id == kRestartId) {
        callbacks_.restart();
      } else if (id == kHideId) {
        callbacks_.hide();
      }
      return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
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
    default:
      break;
  }
  return DefWindowProcW(hwnd(), message, wparam, lparam);
}

}  // namespace qi::ui
