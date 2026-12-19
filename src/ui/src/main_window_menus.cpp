// The main window's menu bar and toolbar: their items and buttons, and the state each one shows.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

#include "main_window_parts.h"
#include "qi/ui/icons.h"
#include "qi/ui/main_window.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

using detail::Id;

constexpr int kToolbarId = 301;

[[nodiscard]] const detail::MenuItem& MenuItemOf(CommandId id) {
  return *std::ranges::find(detail::kMenuItems, id, &detail::MenuItem::id);
}

}  // namespace

bool MainWindow::CreateMenus() {
  const auto append = [](HMENU menu, std::initializer_list<CommandId> items) {
    for (const CommandId id : items) {
      std::wstring text = Text(MenuItemOf(id).text);
      static_cast<void>(AppendMenuW(menu, MF_STRING, Id(id), text.c_str()));
    }
  };
  const auto popup = [&append](std::initializer_list<CommandId> items) {
    // The default style draws an item's icon in the check column, and a check or radio item shows
    // its state as its icon; MFS_CHECKED is for screen readers. MNS_NOCHECK would draw no icon, and
    // MNS_CHECKORBMP the system's check mark in place of a checked item's.
    wil::unique_hmenu menu(CreatePopupMenu());
    if (menu) {
      append(menu.get(), items);
    }
    return menu;
  };
  // A submenu joins its parent: the parent owns it once AppendMenuW succeeds.
  const auto attach = [](HMENU parent, wil::unique_hmenu& submenu, int name) {
    if (AppendMenuW(parent, MF_POPUP, std::bit_cast<UINT_PTR>(submenu.get()), Text(name).c_str()) !=
        0) {
      static_cast<void>(submenu.release());
    }
  };
  wil::unique_hmenu bar(CreateMenu());
  wil::unique_hmenu file = popup({CommandId::kRestartAsAdministrator});
  wil::unique_hmenu theme =
      popup({CommandId::kThemeLight, CommandId::kThemeDark, CommandId::kThemeSystem});
  wil::unique_hmenu view = popup({CommandId::kProcessTree, CommandId::kShowPseudoRows});
  wil::unique_hmenu sets = popup({CommandId::kSaveColumnSet, CommandId::kOrganizeColumnSets});
  wil::unique_hmenu interval =
      popup({CommandId::kInterval1, CommandId::kInterval2, CommandId::kInterval3,
             CommandId::kInterval4, CommandId::kInterval5});
  wil::unique_hmenu options =
      popup({CommandId::kVerifySignatures, CommandId::kCheckOnline, CommandId::kResolveAddresses});
  wil::unique_hmenu help = popup({CommandId::kShowLog, CommandId::kDebugLogFile,
                                  CommandId::kOpenLogFolder, CommandId::kSaveDiagnostics});
  if (!bar || !file || !theme || !view || !sets || !interval || !options || !help) {
    return false;
  }
  static_cast<void>(AppendMenuW(file.get(), MF_SEPARATOR, 0, nullptr));
  append(file.get(), {CommandId::kExit});
  column_sets_ = sets.get();
  append(view.get(), {CommandId::kColumns});
  attach(view.get(), sets, IDS_MENU_COLUMN_SETS);
  append(view.get(), {CommandId::kHighlightColors, CommandId::kHeatmap, CommandId::kShowNtPaths});
  static_cast<void>(AppendMenuW(view.get(), MF_SEPARATOR, 0, nullptr));
  append(view.get(), {CommandId::kRefreshNow, CommandId::kPauseUpdates});
  attach(view.get(), interval, IDS_MENU_UPDATE_INTERVAL);
  static_cast<void>(AppendMenuW(view.get(), MF_SEPARATOR, 0, nullptr));
  attach(view.get(), theme, IDS_MENU_THEME);
  static_cast<void>(AppendMenuW(options.get(), MF_SEPARATOR, 0, nullptr));
  append(options.get(), {CommandId::kSymbols});
  static_cast<void>(AppendMenuW(help.get(), MF_SEPARATOR, 0, nullptr));
  std::wstring about = Text(IDS_MENU_ABOUT);
  static_cast<void>(AppendMenuW(help.get(), MF_STRING, Id(CommandId::kAbout), about.c_str()));
  attach(bar.get(), file, IDS_MENU_FILE);
  attach(bar.get(), view, IDS_MENU_VIEW);
  AddHandlesMenus(bar.get());
  attach(bar.get(), options, IDS_MENU_OPTIONS);
  attach(bar.get(), help, IDS_MENU_HELP);
  if (SetMenu(hwnd(), bar.get()) == 0) {
    return false;
  }
  menu_ = bar.release();  // The window destroys it.
  for (const detail::MenuItem& item : detail::kMenuItems) {
    SetMenuItem(item.id, false, item.check ? std::optional<bool>(false) : std::nullopt);
  }
  return true;
}

void MainWindow::CreateToolbar() {
  toolbar_ = CreateWindowExW(
      0, TOOLBARCLASSNAMEW, L"",
      WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | TBSTYLE_FLAT | TBSTYLE_LIST | TBSTYLE_TOOLTIPS |
          CCS_NODIVIDER | CCS_NORESIZE | CCS_NOPARENTALIGN,
      0, 0, 0, 0, hwnd(), std::bit_cast<HMENU>(static_cast<std::intptr_t>(kToolbarId)),
      GetModuleHandleW(nullptr), nullptr);
  static_cast<void>(SendMessageW(toolbar_, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0));
  // Icon only: mixed buttons, which need TBSTYLE_LIST, draw no text on a button without
  // BTNS_SHOWTEXT, and the text stays the accessible name. Without TBSTYLE_LIST every text draws
  // under its icon. No BTNS_AUTOSIZE, which sizes a button to its text. ApplyIcons sizes the
  // buttons once they and the font are in.
  static_cast<void>(SendMessageW(toolbar_, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_MIXEDBUTTONS));
  std::vector<std::wstring> names;
  names.reserve(kToolCount);
  std::vector<TBBUTTON> buttons;
  for (const detail::Tool& tool : detail::kTools) {
    names.push_back(Text(tool.name));
    buttons.push_back(TBBUTTON{.iBitmap = static_cast<int>(tool.icon),
                               .idCommand = Id(tool.id),
                               .fsState = 0,
                               // Pause Updates stays pressed while paused.
                               .fsStyle = static_cast<BYTE>(
                                   tool.id == CommandId::kPauseUpdates ? BTNS_CHECK : BTNS_BUTTON),
                               .bReserved = {},
                               .dwData = 0,
                               .iString = std::bit_cast<INT_PTR>(names.back().c_str())});
  }
  static_cast<void>(SendMessageW(toolbar_, TB_ADDBUTTONSW, buttons.size(),
                                 std::bit_cast<LPARAM>(buttons.data())));
}

void MainWindow::SetMenuItem(CommandId id, bool enabled, std::optional<bool> checked) {
  const detail::MenuItem& item = MenuItemOf(id);
  const UiIcon icon = checked ? (*checked ? UiIcon::kChecked : UiIcon::kUnchecked) : item.icon;
  MENUITEMINFOW info{};
  info.cbSize = sizeof(MENUITEMINFOW);
  info.fMask = MIIM_STATE | MIIM_BITMAP;
  info.fState =
      (enabled ? MFS_ENABLED : MFS_DISABLED) | (checked.value_or(false) ? MFS_CHECKED : 0U);
  // Pop-up menus draw on the theme's side, so their icons take its ink.
  info.hbmpItem = icons_->MenuBitmap(icon, context_.dialogs.theme->dark(), !enabled);
  static_cast<void>(SetMenuItemInfoW(menu_, Id(id), FALSE, &info));
}

void MainWindow::SetTool(CommandId id, bool enabled) {
  static_cast<void>(SendMessageW(toolbar_, TB_ENABLEBUTTON, Id(id), enabled ? TRUE : FALSE));
}

}  // namespace qi::ui
