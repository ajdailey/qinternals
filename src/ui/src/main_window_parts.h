#pragma once

// The main window's command tables, shared by the main_window*.cpp files.

#include <windows.h>

#include <array>
#include <cstddef>
#include <optional>

#include "qi/controllers/shell_controller.h"
#include "qi/ui/icons.h"
#include "qi/ui/main_window.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui::detail {

// One toolbar button: its command, icon, accessible name, tooltip and ShellController enablement
// row; none for a button another controller's state drives (Pause Updates).
struct Tool {
  CommandId id = CommandId::kExit;
  UiIcon icon = UiIcon::kOpen;
  int name = 0;
  int tip = 0;
  std::optional<controllers::ShellCommand> command;
};

inline constexpr std::array<Tool, kToolCount> kTools{{
    {.id = CommandId::kOpenCapture,
     .icon = UiIcon::kOpen,
     .name = IDS_TOOL_OPEN_CAPTURE,
     .tip = IDS_TIP_OPEN_CAPTURE,
     .command = controllers::ShellCommand::kOpenCapture},
    {.id = CommandId::kSaveCapture,
     .icon = UiIcon::kSave,
     .name = IDS_TOOL_SAVE_CAPTURE,
     .tip = IDS_TIP_SAVE_CAPTURE,
     .command = controllers::ShellCommand::kSaveCapture},
    {.id = CommandId::kCapture,
     .icon = UiIcon::kCapture,
     .name = IDS_TOOL_CAPTURE,
     .tip = IDS_TIP_CAPTURE,
     .command = controllers::ShellCommand::kCapture},
    {.id = CommandId::kAutoscroll,
     .icon = UiIcon::kAutoscroll,
     .name = IDS_TOOL_AUTOSCROLL,
     .tip = IDS_TIP_AUTOSCROLL,
     .command = controllers::ShellCommand::kAutoscroll},
    {.id = CommandId::kPauseUpdates,
     .icon = UiIcon::kPause,
     .name = IDS_TOOL_PAUSE_UPDATES,
     .tip = IDS_TIP_PAUSE_UPDATES,
     .command = std::nullopt},
    {.id = CommandId::kClear,
     .icon = UiIcon::kClear,
     .name = IDS_TOOL_CLEAR,
     .tip = IDS_TIP_CLEAR,
     .command = controllers::ShellCommand::kClear},
    {.id = CommandId::kFilter,
     .icon = UiIcon::kFilter,
     .name = IDS_TOOL_FILTER,
     .tip = IDS_TIP_FILTER,
     .command = controllers::ShellCommand::kFilter},
    {.id = CommandId::kHighlight,
     .icon = UiIcon::kHighlight,
     .name = IDS_TOOL_HIGHLIGHT,
     .tip = IDS_TIP_HIGHLIGHT,
     .command = controllers::ShellCommand::kHighlight},
    {.id = CommandId::kFindHandle,
     .icon = UiIcon::kFind,
     .name = IDS_TOOL_FIND_HANDLE,
     .tip = IDS_TIP_FIND_HANDLE,
     .command = controllers::ShellCommand::kFindHandle},
    {.id = CommandId::kUnlock,
     .icon = UiIcon::kUnlock,
     .name = IDS_TOOL_UNLOCK,
     .tip = IDS_TIP_UNLOCK,
     .command = controllers::ShellCommand::kUnlock},
    {.id = CommandId::kProperties,
     .icon = UiIcon::kProperties,
     .name = IDS_TOOL_PROPERTIES,
     .tip = IDS_TIP_PROPERTIES,
     .command = controllers::ShellCommand::kProperties},
    {.id = CommandId::kKill,
     .icon = UiIcon::kKill,
     .name = IDS_TOOL_KILL,
     .tip = IDS_TIP_KILL,
     .command = controllers::ShellCommand::kKill},
}};

// One menu item with an icon; `checked` for a check or radio item.
struct MenuItem {
  CommandId id;
  int text;
  UiIcon icon;
  bool check;
};

inline constexpr std::array<MenuItem, 34> kMenuItems{{
    {.id = CommandId::kRestartAsAdministrator,
     .text = IDS_MENU_RESTART_ADMIN,
     .icon = UiIcon::kShield,
     .check = false},
    {.id = CommandId::kExit, .text = IDS_MENU_EXIT, .icon = UiIcon::kQuit, .check = false},
    {.id = CommandId::kThemeLight,
     .text = IDS_MENU_THEME_LIGHT,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kThemeDark,
     .text = IDS_MENU_THEME_DARK,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kThemeSystem,
     .text = IDS_MENU_THEME_SYSTEM,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kProcessTree,
     .text = IDS_MENU_PROCESS_TREE,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kShowPseudoRows,
     .text = IDS_MENU_SHOW_PSEUDO_ROWS,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kColumns, .text = IDS_MENU_COLUMNS, .icon = UiIcon::kColumns, .check = false},
    {.id = CommandId::kSaveColumnSet,
     .text = IDS_MENU_SAVE_COLUMN_SET,
     .icon = UiIcon::kSave,
     .check = false},
    {.id = CommandId::kOrganizeColumnSets,
     .text = IDS_MENU_ORGANIZE_COLUMN_SETS,
     .icon = UiIcon::kColumns,
     .check = false},
    {.id = CommandId::kHighlightColors,
     .text = IDS_MENU_HIGHLIGHT_COLORS,
     .icon = UiIcon::kHighlight,
     .check = false},
    {.id = CommandId::kHeatmap,
     .text = IDS_MENU_HEATMAP,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kInterval1,
     .text = IDS_MENU_INTERVAL_1,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kInterval2,
     .text = IDS_MENU_INTERVAL_2,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kInterval3,
     .text = IDS_MENU_INTERVAL_3,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kInterval4,
     .text = IDS_MENU_INTERVAL_4,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kInterval5,
     .text = IDS_MENU_INTERVAL_5,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kRefreshNow,
     .text = IDS_MENU_REFRESH_NOW,
     .icon = UiIcon::kRefresh,
     .check = false},
    {.id = CommandId::kPauseUpdates,
     .text = IDS_MENU_PAUSE_UPDATES,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kShowLowerPane,
     .text = IDS_MENU_SHOW_LOWER_PANE,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kLowerHandles,
     .text = IDS_MENU_LOWER_HANDLES,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kLowerModules,
     .text = IDS_MENU_LOWER_MODULES,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kLowerThreads,
     .text = IDS_MENU_LOWER_THREADS,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kShowNtPaths,
     .text = IDS_MENU_SHOW_NT_PATHS,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kFindHandle,
     .text = IDS_MENU_FIND_HANDLE,
     .icon = UiIcon::kFind,
     .check = false},
    {.id = CommandId::kVerifySignatures,
     .text = IDS_MENU_VERIFY_SIGNATURES,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kCheckOnline,
     .text = IDS_MENU_CHECK_ONLINE,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kResolveAddresses,
     .text = IDS_MENU_RESOLVE_ADDRESSES,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kShowLog, .text = IDS_MENU_SHOW_LOG, .icon = UiIcon::kHelp, .check = false},
    {.id = CommandId::kDebugLogFile,
     .text = IDS_MENU_DEBUG_LOG_FILE,
     .icon = UiIcon::kUnchecked,
     .check = true},
    {.id = CommandId::kOpenLogFolder,
     .text = IDS_MENU_OPEN_LOG_FOLDER,
     .icon = UiIcon::kOpen,
     .check = false},
    {.id = CommandId::kSaveDiagnostics,
     .text = IDS_MENU_SAVE_DIAGNOSTICS,
     .icon = UiIcon::kSave,
     .check = false},
    {.id = CommandId::kAbout, .text = IDS_MENU_ABOUT, .icon = UiIcon::kAbout, .check = false},
    {.id = CommandId::kSymbols,
     .text = IDS_MENU_SYMBOLS,
     .icon = UiIcon::kProperties,
     .check = false},
}};

inline constexpr std::array<int, kTabCount> kTabNames{
    IDS_TAB_PROCESSES, IDS_TAB_ACTIVITY, IDS_TAB_HANDLES, IDS_TAB_MODULES, IDS_TAB_NETWORK};

[[nodiscard]] constexpr WORD Id(CommandId id) noexcept { return static_cast<WORD>(id); }

// The shortcuts other than the tabs' Ctrl+1 to Ctrl+5. Space yields to a text field or button with
// the focus (MainWindow::FocusTakes).
inline constexpr std::array<ACCEL, 7> kShortcuts{{
    {.fVirt = FVIRTKEY, .key = VK_F5, .cmd = Id(CommandId::kRefreshNow)},
    {.fVirt = FVIRTKEY, .key = VK_SPACE, .cmd = Id(CommandId::kPauseUpdates)},
    {.fVirt = FCONTROL | FVIRTKEY, .key = L'T', .cmd = Id(CommandId::kProcessTree)},
    {.fVirt = FCONTROL | FVIRTKEY, .key = L'L', .cmd = Id(CommandId::kShowLowerPane)},
    {.fVirt = FCONTROL | FVIRTKEY, .key = L'H', .cmd = Id(CommandId::kLowerHandles)},
    {.fVirt = FCONTROL | FVIRTKEY, .key = L'D', .cmd = Id(CommandId::kLowerModules)},
    {.fVirt = FCONTROL | FSHIFT | FVIRTKEY, .key = L'F', .cmd = Id(CommandId::kFindHandle)},
}};

}  // namespace qi::ui::detail
