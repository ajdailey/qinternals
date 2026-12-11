#pragma once

#include <windows.h>

#include <variant>

namespace qi::ui_native {

// WM_UAHDRAWMENU: fill the menu bar of `menu` in `dc`.
struct MenuBarFill {
  HMENU menu = nullptr;
  HDC dc = nullptr;
};

// WM_UAHDRAWMENUITEM: draw item `position` of `menu`; `draw` holds the DC, the item's rectangle
// and its ODS_* state for the call.
struct MenuBarItem {
  const DRAWITEMSTRUCT* draw = nullptr;
  HMENU menu = nullptr;
  int position = 0;
};

using MenuBarMessage = std::variant<std::monostate, MenuBarFill, MenuBarItem>;

// The two undocumented messages Windows sends a window to draw its menu bar, decoded: a fill
// (WM_UAHDRAWMENU, 0x91) or an item (WM_UAHDRAWMENUITEM, 0x92). Any other message, or a null
// lParam, is std::monostate. The pointers are valid for the message's call only.
[[nodiscard]] MenuBarMessage DecodeMenuBarMessage(const MSG& message) noexcept;

}  // namespace qi::ui_native
