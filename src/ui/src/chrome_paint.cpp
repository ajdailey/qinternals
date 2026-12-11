#include "qi/ui/chrome_paint.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <uxtheme.h>
#include <vssym32.h>
#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <string>
#include <variant>

#include "qi/ui/theme.h"
#include "qi/ui/win32_dispatcher.h"
#include "qi/ui_native/menu_bar.h"

namespace qi::ui {
namespace {

constexpr UINT_PTR kMenuBarSubclass = 0x5149'0001;
constexpr UINT_PTR kTabStripSubclass = 0x5149'0002;
constexpr UINT_PTR kHeaderSubclass = 0x5149'0003;
constexpr UINT_PTR kDisabledTextSubclass = 0x5149'0004;
constexpr UINT_PTR kEditBorderSubclass = 0x5149'0005;
constexpr UINT_PTR kPushButtonSubclass = 0x5149'0006;
constexpr UINT_PTR kScrollCornerSubclass = 0x5149'0007;
constexpr int kButtonTextInset = 3;  // The theme's push button content margin.
constexpr std::size_t kItemTextLength = 128;
constexpr int kSelectedGrow = 2;  // The selected tab stands out this far, as the control draws it.
constexpr int kFocusInset = 3;

[[nodiscard]] const Chrome& ChromeOf(DWORD_PTR data) noexcept {
  return *std::bit_cast<const Chrome*>(data);
}

[[nodiscard]] DWORD_PTR DataOf(const Chrome* chrome) noexcept {
  return std::bit_cast<DWORD_PTR>(chrome);
}

// Runs a subclass procedure's `body` with the palette, as one UI task inside a first show
// (ShowMessageTask): an exception is logged at ERROR and the message goes to the next procedure,
// as Window's procedure does with DefWindowProcW.
template <typename Body>
LRESULT Guarded(DWORD_PTR data, HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                const Body& body) noexcept {
  const Chrome& chrome = ChromeOf(data);
  const ShowMessageTask timed(*chrome.dispatcher);
  try {
    return body(*chrome.palette);
  } catch (...) {
    chrome.dispatcher->Failed(L"subclass message");
    return DefSubclassProc(window, message, wparam, lparam);
  }
}

void Fill(HDC dc, const RECT& rect, COLORREF color) noexcept {
  static_cast<void>(SetDCBrushColor(dc, color));
  static_cast<void>(FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH))));
}

void Outline(HDC dc, const RECT& rect, COLORREF color) noexcept {
  static_cast<void>(SetDCBrushColor(dc, color));
  static_cast<void>(FrameRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH))));
}

// The menu bar's rectangle in window coordinates.
[[nodiscard]] bool BarRect(HWND window, RECT& bar) noexcept {
  MENUBARINFO info{};
  info.cbSize = sizeof(MENUBARINFO);
  RECT frame{};
  if (GetMenuBarInfo(window, OBJID_MENU, 0, &info) == 0 || GetWindowRect(window, &frame) == 0) {
    return false;
  }
  bar = info.rcBar;
  static_cast<void>(OffsetRect(&bar, -frame.left, -frame.top));
  return true;
}

// The row under the menu bar in window coordinates: the client area's top edge less one pixel,
// which Windows paints light.
[[nodiscard]] bool LineRect(HWND window, RECT& line) noexcept {
  RECT client{};
  RECT frame{};
  if (GetClientRect(window, &client) == 0 || GetWindowRect(window, &frame) == 0) {
    return false;
  }
  std::array<POINT, 2> corners{POINT{.x = client.left, .y = client.top},
                               POINT{.x = client.right, .y = client.bottom}};
  static_cast<void>(MapWindowPoints(window, nullptr, corners.data(), 2));
  const int top = corners.at(0).y - frame.top;
  line = RECT{.left = corners.at(0).x - frame.left,
              .top = top - 1,
              .right = corners.at(1).x - frame.left,
              .bottom = top};
  return true;
}

void PaintLine(HWND window, const Palette& palette) noexcept {
  RECT line{};
  if (!LineRect(window, line)) {
    return;
  }
  const wil::unique_hdc_window dc = wil::GetWindowDC(window);
  if (dc) {
    Fill(dc.get(), line, palette.window);
  }
}

void DrawBarItem(const ui_native::MenuBarItem& item, const Palette& palette) {
  const DRAWITEMSTRUCT& draw = *item.draw;
  const UINT state = draw.itemState;
  const COLORREF back = (state & ODS_SELECTED) != 0   ? palette.selected
                        : (state & ODS_HOTLIGHT) != 0 ? palette.hot
                                                      : palette.window;
  const bool dimmed = (state & (ODS_GRAYED | ODS_DISABLED | ODS_INACTIVE)) != 0;
  Fill(draw.hDC, draw.rcItem, back);
  std::array<wchar_t, kItemTextLength> text{};
  MENUITEMINFOW info{};
  info.cbSize = sizeof(MENUITEMINFOW);
  info.fMask = MIIM_STRING;
  info.dwTypeData = text.data();
  info.cch = static_cast<UINT>(text.size() - 1);
  if (GetMenuItemInfoW(item.menu, static_cast<UINT>(item.position), TRUE, &info) == 0) {
    return;
  }
  UINT format = DT_CENTER | DT_SINGLELINE | DT_VCENTER;
  if ((state & ODS_NOACCEL) != 0) {
    format |= DT_HIDEPREFIX;
  }
  RECT rect = draw.rcItem;
  static_cast<void>(SetBkMode(draw.hDC, TRANSPARENT));
  static_cast<void>(SetTextColor(draw.hDC, dimmed ? palette.dim : palette.text));
  static_cast<void>(DrawTextW(draw.hDC, text.data(), -1, &rect, format));
}

LRESULT CALLBACK MenuBarProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                  UINT_PTR /*id*/, DWORD_PTR data) {
  return Guarded(data, window, message, wparam, lparam, [&](const Palette& palette) -> LRESULT {
    MSG raw{};
    raw.hwnd = window;
    raw.message = message;
    raw.wParam = wparam;
    raw.lParam = lparam;
    const ui_native::MenuBarMessage decoded = ui_native::DecodeMenuBarMessage(raw);
    if (const auto* fill = std::get_if<ui_native::MenuBarFill>(&decoded)) {
      RECT bar{};
      if (BarRect(window, bar)) {
        Fill(fill->dc, bar, palette.window);
      }
      return 0;
    }
    if (const auto* item = std::get_if<ui_native::MenuBarItem>(&decoded)) {
      DrawBarItem(*item, palette);
      return 0;
    }
    if (message == WM_NCPAINT || message == WM_NCACTIVATE) {
      const LRESULT result = DefSubclassProc(window, message, wparam, lparam);
      PaintLine(window, palette);
      return result;
    }
    if (message == WM_PRINT && (lparam & PRF_NONCLIENT) != 0) {
      const LRESULT result = DefSubclassProc(window, message, wparam, lparam);
      RECT line{};
      if (LineRect(window, line)) {
        Fill(std::bit_cast<HDC>(wparam), line, palette.window);
      }
      return result;
    }
    return DefSubclassProc(window, message, wparam, lparam);
  });
}

void PaintTabs(HWND tabs, HDC dc, const Palette& palette) {
  RECT client{};
  static_cast<void>(GetClientRect(tabs, &client));
  Fill(dc, client, palette.window);
  const int count = TabCtrl_GetItemCount(tabs);
  const int selected = TabCtrl_GetCurSel(tabs);
  const auto font = std::bit_cast<HFONT>(SendMessageW(tabs, WM_GETFONT, 0, 0));
  const auto selected_font = wil::SelectObject(dc, font);
  static_cast<void>(SetBkMode(dc, TRANSPARENT));
  static_cast<void>(SetTextColor(dc, palette.text));
  LONG strip_bottom = client.top;
  for (int i = 0; i < count; ++i) {
    RECT rect{};
    if (TabCtrl_GetItemRect(tabs, i, &rect) == 0) {
      continue;
    }
    const bool on = i == selected;
    if (on) {
      rect.top -= kSelectedGrow;
      rect.left -= kSelectedGrow;
      rect.right += kSelectedGrow;
    }
    strip_bottom = std::max(strip_bottom, rect.bottom);
    Fill(dc, rect, on ? palette.selected : palette.window);
    Outline(dc, rect, palette.line);
    std::array<wchar_t, kItemTextLength> text{};
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    item.pszText = text.data();
    item.cchTextMax = static_cast<int>(text.size() - 1);
    static_cast<void>(TabCtrl_GetItem(tabs, i, &item));
    static_cast<void>(DrawTextW(dc, text.data(), -1, &rect,
                                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_HIDEPREFIX));
    if (on && GetFocus() == tabs) {
      RECT focus = rect;
      static_cast<void>(InflateRect(&focus, -kFocusInset, -kFocusInset));
      static_cast<void>(DrawFocusRect(dc, &focus));
    }
  }
  Fill(dc,
       RECT{.left = client.left,
            .top = strip_bottom - 1,
            .right = client.right,
            .bottom = strip_bottom},
       palette.line);
}

LRESULT CALLBACK TabStripProcedure(HWND tabs, UINT message, WPARAM wparam, LPARAM lparam,
                                   UINT_PTR /*id*/, DWORD_PTR data) {
  return Guarded(data, tabs, message, wparam, lparam, [&](const Palette& palette) -> LRESULT {
    switch (message) {
      case WM_ERASEBKGND:
        return 1;
      case WM_PAINT:
        if (wparam == 0) {
          PAINTSTRUCT paint{};
          const wil::unique_hdc_paint dc = wil::BeginPaint(tabs, &paint);
          if (dc) {
            PaintTabs(tabs, dc.get(), palette);
          }
          return 0;
        }
        PaintTabs(tabs, std::bit_cast<HDC>(wparam), palette);
        return 0;
      case WM_PRINTCLIENT:
        PaintTabs(tabs, std::bit_cast<HDC>(wparam), palette);
        return 0;
      default:
        return DefSubclassProc(tabs, message, wparam, lparam);
    }
  });
}

LRESULT CALLBACK HeaderProcedure(HWND list, UINT message, WPARAM wparam, LPARAM lparam,
                                 UINT_PTR /*id*/, DWORD_PTR data) {
  return Guarded(data, list, message, wparam, lparam, [&](const Palette& palette) -> LRESULT {
    if (message == WM_NOTIFY && lparam != 0) {
      const auto* header = std::bit_cast<const NMHDR*>(lparam);
      if (header->code == NM_CUSTOMDRAW && header->hwndFrom == ListView_GetHeader(list)) {
        const auto* draw = std::bit_cast<const NMCUSTOMDRAW*>(lparam);
        if (draw->dwDrawStage == CDDS_PREPAINT) {
          return CDRF_NOTIFYITEMDRAW;
        }
        if (draw->dwDrawStage == CDDS_ITEMPREPAINT) {
          static_cast<void>(SetTextColor(draw->hdc, palette.text));
          return CDRF_DODEFAULT;
        }
      }
    }
    return DefSubclassProc(list, message, wparam, lparam);
  });
}

// Marks a push button whose text DisabledTextProcedure repaints; forwards every message.
LRESULT CALLBACK PushButtonProcedure(HWND button, UINT message, WPARAM wparam, LPARAM lparam,
                                     UINT_PTR /*id*/, DWORD_PTR /*data*/) {
  return DefSubclassProc(button, message, wparam, lparam);
}

// True for a disabled push button MarkPushButton marked, which DarkMode_Explorer draws #cccccc.
// No class read: MarkPushButton read it once, when the theme was applied.
[[nodiscard]] bool DisabledTextButton(HWND control) noexcept {
  DWORD_PTR data = 0;
  return IsWindowEnabled(control) == FALSE &&
         GetWindowSubclass(control, &PushButtonProcedure, kPushButtonSubclass, &data) != FALSE;
}

// Repaints `button`'s text in `color` where the theme drew it: the theme's disabled background
// over the text, then the text centered as the button centers it.
void DimButtonText(HWND button, HDC dc, const RECT& rect, COLORREF color) {
  const int length = GetWindowTextLengthW(button);
  if (length <= 0) {
    return;
  }
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  text.resize(
      static_cast<std::size_t>(std::max(0, GetWindowTextW(button, text.data(), length + 1))));
  const auto font = std::bit_cast<HGDIOBJ>(SendMessageW(button, WM_GETFONT, 0, 0));
  const auto selected =
      wil::SelectObject(dc, font != nullptr ? font : GetStockObject(DEFAULT_GUI_FONT));
  RECT size{};
  static_cast<void>(DrawTextW(dc, text.data(), static_cast<int>(text.size()), &size,
                              DT_CALCRECT | DT_SINGLELINE | DT_HIDEPREFIX));
  const LONG width = size.right - size.left;
  const LONG left = rect.left + (((rect.right - rect.left) - width) / 2);
  RECT area{.left = left,
            .top = rect.top + kButtonTextInset,
            .right = std::min(left + width + 1, rect.right - kButtonTextInset),
            .bottom = rect.bottom - kButtonTextInset};
  const wil::unique_htheme theme(OpenThemeData(button, L"Button"));
  if (theme) {
    static_cast<void>(
        DrawThemeBackground(theme.get(), dc, BP_PUSHBUTTON, PBS_DISABLED, &rect, &area));
  }
  static_cast<void>(SetBkMode(dc, TRANSPARENT));
  static_cast<void>(SetTextColor(dc, color));
  static_cast<void>(DrawTextW(dc, text.data(), static_cast<int>(text.size()), &area,
                              DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_HIDEPREFIX));
}

LRESULT CALLBACK DisabledTextProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                       UINT_PTR /*id*/, DWORD_PTR data) {
  return Guarded(data, window, message, wparam, lparam, [&](const Palette& palette) -> LRESULT {
    if (message == WM_NOTIFY && lparam != 0) {
      const auto* draw = std::bit_cast<const NMCUSTOMDRAW*>(lparam);
      // The stage first: a list view's item stages never reach the button check.
      if (draw->hdr.code == NM_CUSTOMDRAW &&
          (draw->dwDrawStage == CDDS_PREPAINT || draw->dwDrawStage == CDDS_POSTPAINT) &&
          DisabledTextButton(draw->hdr.hwndFrom)) {
        if (draw->dwDrawStage == CDDS_PREPAINT) {
          return CDRF_NOTIFYPOSTPAINT;
        }
        DimButtonText(draw->hdr.hwndFrom, draw->hdc, draw->rc, palette.disabled);
        return CDRF_DODEFAULT;
      }
    }
    return DefSubclassProc(window, message, wparam, lparam);
  });
}

// Paints `edit`'s two-pixel client edge over the theme's: the outer ring in the line color, the
// inner ring in the field color.
void FrameEdit(HWND edit, HDC dc, const Palette& palette) {
  RECT frame{};
  if (GetWindowRect(edit, &frame) == 0) {
    return;
  }
  const int width = frame.right - frame.left;
  const int height = frame.bottom - frame.top;
  Outline(dc, RECT{.left = 0, .top = 0, .right = width, .bottom = height}, palette.line);
  Outline(dc, RECT{.left = 1, .top = 1, .right = width - 1, .bottom = height - 1}, palette.field);
}

LRESULT CALLBACK EditBorderProcedure(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
                                     UINT_PTR /*id*/, DWORD_PTR data) {
  return Guarded(data, edit, message, wparam, lparam, [&](const Palette& palette) -> LRESULT {
    const LRESULT result = DefSubclassProc(edit, message, wparam, lparam);
    if (message == WM_NCPAINT) {
      const wil::unique_hdc_window dc = wil::GetWindowDC(edit);
      if (dc) {
        FrameEdit(edit, dc.get(), palette);
      }
    } else if (message == WM_PRINT && (lparam & PRF_NONCLIENT) != 0) {
      FrameEdit(edit, std::bit_cast<HDC>(wparam), palette);
    }
    return result;
  });
}

// Paints the square where `control`'s scroll bars meet, in window coordinates; nothing while
// either bar is hidden.
void FillScrollCorner(HWND control, HDC dc, const Palette& palette) {
  SCROLLBARINFO across{};
  across.cbSize = sizeof(SCROLLBARINFO);
  SCROLLBARINFO down = across;
  RECT frame{};
  if (GetScrollBarInfo(control, OBJID_HSCROLL, &across) == 0 ||
      GetScrollBarInfo(control, OBJID_VSCROLL, &down) == 0 || GetWindowRect(control, &frame) == 0 ||
      ((across.rgstate[0] | down.rgstate[0]) & STATE_SYSTEM_INVISIBLE) != 0) {
    return;
  }
  RECT corner{.left = down.rcScrollBar.left,
              .top = across.rcScrollBar.top,
              .right = down.rcScrollBar.right,
              .bottom = across.rcScrollBar.bottom};
  static_cast<void>(OffsetRect(&corner, -frame.left, -frame.top));
  Fill(dc, corner, palette.window);
}

LRESULT CALLBACK ScrollCornerProcedure(HWND control, UINT message, WPARAM wparam, LPARAM lparam,
                                       UINT_PTR /*id*/, DWORD_PTR data) {
  return Guarded(data, control, message, wparam, lparam, [&](const Palette& palette) -> LRESULT {
    const LRESULT result = DefSubclassProc(control, message, wparam, lparam);
    if (message == WM_NCPAINT) {
      const wil::unique_hdc_window dc = wil::GetWindowDC(control);
      if (dc) {
        FillScrollCorner(control, dc.get(), palette);
      }
    }
    return result;
  });
}

}  // namespace

void SetScrollCorner(HWND control, const Chrome* chrome) {
  if (chrome != nullptr) {
    static_cast<void>(
        SetWindowSubclass(control, &ScrollCornerProcedure, kScrollCornerSubclass, DataOf(chrome)));
  } else {
    static_cast<void>(RemoveWindowSubclass(control, &ScrollCornerProcedure, kScrollCornerSubclass));
  }
}

void SetDisabledButtonText(HWND window, const Chrome* chrome) {
  if (chrome != nullptr) {
    static_cast<void>(
        SetWindowSubclass(window, &DisabledTextProcedure, kDisabledTextSubclass, DataOf(chrome)));
  } else {
    static_cast<void>(RemoveWindowSubclass(window, &DisabledTextProcedure, kDisabledTextSubclass));
  }
}

void MarkPushButton(HWND button, const Chrome* chrome) {
  const auto style = static_cast<DWORD>(GetWindowLongPtrW(button, GWL_STYLE));
  const DWORD type = style & BS_TYPEMASK;
  const bool text = (type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON) && (style & BS_ICON) == 0;
  if (chrome != nullptr && text) {
    static_cast<void>(SetWindowSubclass(button, &PushButtonProcedure, kPushButtonSubclass, 0));
  } else {
    static_cast<void>(RemoveWindowSubclass(button, &PushButtonProcedure, kPushButtonSubclass));
  }
}

void SetEditBorder(HWND edit, const Chrome* chrome) {
  if (chrome != nullptr) {
    static_cast<void>(
        SetWindowSubclass(edit, &EditBorderProcedure, kEditBorderSubclass, DataOf(chrome)));
  } else {
    static_cast<void>(RemoveWindowSubclass(edit, &EditBorderProcedure, kEditBorderSubclass));
  }
}

void SetMenuBarColors(HWND window, const Chrome* chrome) {
  if (GetMenu(window) == nullptr) {
    return;
  }
  if (chrome != nullptr) {
    static_cast<void>(
        SetWindowSubclass(window, &MenuBarProcedure, kMenuBarSubclass, DataOf(chrome)));
  } else {
    static_cast<void>(RemoveWindowSubclass(window, &MenuBarProcedure, kMenuBarSubclass));
  }
  static_cast<void>(DrawMenuBar(window));
}

void SetTabStripColors(HWND tabs, const Chrome* chrome) {
  if (chrome != nullptr) {
    static_cast<void>(
        SetWindowSubclass(tabs, &TabStripProcedure, kTabStripSubclass, DataOf(chrome)));
  } else {
    static_cast<void>(RemoveWindowSubclass(tabs, &TabStripProcedure, kTabStripSubclass));
  }
  static_cast<void>(InvalidateRect(tabs, nullptr, TRUE));
}

void SetHeaderTextColor(HWND list, const Chrome* chrome) {
  if (chrome != nullptr) {
    static_cast<void>(SetWindowSubclass(list, &HeaderProcedure, kHeaderSubclass, DataOf(chrome)));
  } else {
    static_cast<void>(RemoveWindowSubclass(list, &HeaderProcedure, kHeaderSubclass));
  }
}

}  // namespace qi::ui
