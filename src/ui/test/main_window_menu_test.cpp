// The icons of the menu commands, which also show a check or radio item's state.

#include <gtest/gtest.h>
#include <windows.h>

#include <vector>

#include "gui_fixture.h"
#include "qi/ui/main_window.h"

namespace qi::ui::test {
namespace {

using MainWindowMenuTest = GuiTest;

[[nodiscard]] int IdOf(CommandId id) { return static_cast<int>(id); }

struct Item {
  int id = 0;
  bool checked = false;
  HBITMAP icon = nullptr;
};

[[nodiscard]] DWORD StyleOf(HMENU menu) {
  MENUINFO info{};
  info.cbSize = sizeof(MENUINFO);
  info.fMask = MIM_STYLE;
  EXPECT_NE(GetMenuInfo(menu, &info), FALSE);
  return info.dwStyle;
}

// Appends the commands of `menu` and its submenus to `items`, and each pop-up menu to `popups`.
void Walk(HMENU menu, std::vector<Item>& items, std::vector<HMENU>& popups) {
  for (int i = 0; i < GetMenuItemCount(menu); ++i) {
    MENUITEMINFOW info{};
    info.cbSize = sizeof(MENUITEMINFOW);
    info.fMask = MIIM_FTYPE | MIIM_ID | MIIM_STATE | MIIM_SUBMENU | MIIM_BITMAP;
    ASSERT_NE(GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &info), FALSE);
    if (info.hSubMenu != nullptr) {
      popups.push_back(info.hSubMenu);
      Walk(info.hSubMenu, items, popups);
    } else if ((info.fType & MFT_SEPARATOR) == 0) {
      items.push_back({.id = static_cast<int>(info.wID),
                       .checked = (info.fState & MFS_CHECKED) != 0,
                       .icon = info.hbmpItem});
    }
  }
}

// MNS_NOCHECK leaves out the icons and, with them, every check and radio state.
TEST_F(MainWindowMenuTest, EveryCommandHasAnIconInAMenuThatDrawsIt) {
  Start();
  std::vector<Item> items;
  std::vector<HMENU> popups;
  Walk(GetMenu(app().window().hwnd()), items, popups);
  EXPECT_FALSE(items.empty());
  for (const Item& item : items) {
    EXPECT_NE(item.icon, nullptr) << "command " << item.id;
  }
  EXPECT_FALSE(popups.empty());
  for (HMENU popup : popups) {
    EXPECT_EQ(StyleOf(popup) & (MNS_NOCHECK | MNS_CHECKORBMP), 0U);
  }
}

TEST_F(MainWindowMenuTest, ACheckItemsIconFollowsItsState) {
  Start();
  const auto heatmap = [this] {
    std::vector<Item> items;
    std::vector<HMENU> popups;
    Walk(GetMenu(app().window().hwnd()), items, popups);
    for (const Item& item : items) {
      if (item.id == IdOf(CommandId::kHeatmap)) {
        return item;
      }
    }
    ADD_FAILURE() << "no Heatmap Shading command";
    return Item{};
  };
  const Item off = heatmap();
  EXPECT_FALSE(off.checked);
  SendCommand(IdOf(CommandId::kHeatmap));
  ASSERT_TRUE(Pump([&heatmap] { return heatmap().checked; }));
  EXPECT_NE(heatmap().icon, off.icon);
  SendCommand(IdOf(CommandId::kHeatmap));
  ASSERT_TRUE(Pump([&heatmap] { return !heatmap().checked; }));
  EXPECT_EQ(heatmap().icon, off.icon);
}

}  // namespace
}  // namespace qi::ui::test
