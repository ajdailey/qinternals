#include "qi/ui_native/menu_bar.h"

#include <windows.h>

#include <bit>
#include <variant>

namespace qi::ui_native {
namespace {

constexpr UINT kUahDrawMenu = 0x0091;
constexpr UINT kUahDrawMenuItem = 0x0092;

// UAHMENU (undocumented): the menu and DC of WM_UAHDRAWMENU.
struct UahMenu {
  HMENU menu;
  HDC dc;
  DWORD flags;
};

// The leading fields of UAHDRAWMENUITEM (undocumented); the item's position follows the menu.
struct UahDrawMenuItem {
  DRAWITEMSTRUCT draw;
  UahMenu menu;
  int position;
};

}  // namespace

MenuBarMessage DecodeMenuBarMessage(const MSG& message) noexcept {
  if (message.lParam == 0) {
    return std::monostate{};
  }
  if (message.message == kUahDrawMenu) {
    const auto* menu = std::bit_cast<const UahMenu*>(message.lParam);
    return MenuBarFill{.menu = menu->menu, .dc = menu->dc};
  }
  if (message.message == kUahDrawMenuItem) {
    const auto* item = std::bit_cast<const UahDrawMenuItem*>(message.lParam);
    return MenuBarItem{.draw = &item->draw, .menu = item->menu.menu, .position = item->position};
  }
  return std::monostate{};
}

}  // namespace qi::ui_native
