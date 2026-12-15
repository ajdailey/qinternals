// The main window's part of the Processes tab: its commands from the menu, the toolbar and the
// shortcuts, and what the menu, the toolbar and the status row show of its state. The tab itself
// is ProcessesPage.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <bit>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include "main_window_parts.h"
#include "qi/controllers/processes_controller.h"
#include "qi/services/settings_service.h"
#include "qi/ui/main_window.h"
#include "qi/ui/processes_dialogs.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {

using detail::Id;

namespace {

// A set's name as a menu shows it: an ampersand doubled, so it marks no mnemonic.
[[nodiscard]] std::wstring MenuTextOf(const std::wstring& name) {
  std::wstring text;
  for (const wchar_t c : name) {
    text.append(c == L'&' ? 2 : 1, c);
  }
  return text;
}

// The label of `id` with the percent at `decimals` places, or without a number while it is unknown
// or failed.
[[nodiscard]] std::wstring FigureText(int id, const controllers::SystemFigure& figure,
                                      int decimals) {
  std::wstring text = Format(
      id, figure.percent ? std::format(L"{:.{}f}%", *figure.percent, decimals) : std::wstring());
  text.erase(text.find_last_not_of(L' ') + 1);
  return text;
}

[[nodiscard]] TTTOOLINFOW CountersTool(HWND counters, std::wstring& text) {
  TTTOOLINFOW tool{};
  tool.cbSize = sizeof(TTTOOLINFOW);
  tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
  tool.hwnd = GetParent(counters);
  tool.uId = std::bit_cast<UINT_PTR>(counters);
  tool.lpszText = text.data();
  return tool;
}

}  // namespace

bool MainWindow::OnProcessesCommand(CommandId id) {
  if (processes_ == nullptr) {
    return false;
  }
  const auto& on = processes_state_.enablement;
  const auto open = [this](bool enabled, void (ProcessesDialogs::*dialog)()) {
    if (enabled) {
      Defer(L"open dialog", [this, dialog] {
        if (Accepting()) {
          (dialogs_.*dialog)();
        }
      });
    }
  };
  using controllers::ProcessCommand;
  if (id >= CommandId::kColumnSet1) {
    const auto set = static_cast<std::size_t>(Id(id) - Id(CommandId::kColumnSet1));
    if (set < processes_state_.column_sets.size()) {
      // A copy: the load publishes a new state.
      processes_->LoadColumnSet(std::wstring(processes_state_.column_sets.at(set).name));
    }
    return true;
  }
  switch (id) {
    case CommandId::kColumns:
      open(on.enabled(ProcessCommand::kColumns), &ProcessesDialogs::OpenColumns);
      return true;
    case CommandId::kSaveColumnSet:
      open(on.enabled(ProcessCommand::kColumnSets), &ProcessesDialogs::OpenSaveColumnSet);
      return true;
    case CommandId::kOrganizeColumnSets:
      open(on.enabled(ProcessCommand::kColumnSets), &ProcessesDialogs::OpenColumnSets);
      return true;
    case CommandId::kHighlightColors:
      open(on.enabled(ProcessCommand::kHighlights), &ProcessesDialogs::OpenHighlights);
      return true;
    case CommandId::kHeatmap:
      processes_->ToggleHeatmap();
      return true;
    case CommandId::kInterval1:
    case CommandId::kInterval2:
    case CommandId::kInterval3:
    case CommandId::kInterval4:
    case CommandId::kInterval5:
      processes_->SetInterval(services::kUpdateIntervals.at(
          static_cast<std::size_t>(Id(id) - Id(CommandId::kInterval1))));
      return true;
    case CommandId::kRefreshNow:
      processes_->RefreshNow();
      return true;
    case CommandId::kPauseUpdates:
      processes_->TogglePause();
      return true;
    case CommandId::kProcessTree:
      processes_->ShowTree();
      return true;
    case CommandId::kShowPseudoRows:
      processes_->TogglePseudoRows();
      return true;
    case CommandId::kShowLowerPane:
      processes_->ToggleLowerPane();
      return true;
    case CommandId::kLowerHandles:
      processes_->ShowLowerPane(services::LowerView::kHandles);
      return true;
    case CommandId::kLowerModules:
      processes_->ShowLowerPane(services::LowerView::kModules);
      return true;
    default:
      return false;
  }
}

void MainWindow::ShowProcessesState(const controllers::ProcessesState& state) {
  Win32Dispatcher& dispatcher = *context_.dialogs.dispatcher;
  const UiSpan shown(dispatcher, L"ShowProcessesState");
  const bool paused = state.updates == controllers::UpdateMode::kPaused;
  const bool paused_changed =
      paused != (processes_state_.updates == controllers::UpdateMode::kPaused);
  // A new pair changes the figures alone: the menus are left as they are, open or not.
  const controllers::ProcessesState& before = processes_state_;
  const bool sets_changed = state.column_sets != before.column_sets;
  const bool menus_changed =
      sets_changed || paused_changed || state.enablement != before.enablement ||
      state.order != before.order || state.heatmap != before.heatmap ||
      state.interval != before.interval || state.show_pseudo_rows != before.show_pseudo_rows ||
      state.lower_pane != before.lower_pane || state.lower_view != before.lower_view;
  processes_state_ = state;
  if (menus_changed) {
    const UiSpan step(dispatcher, L"ShowProcessesState menus");
    ShowProcessesMenus(state, sets_changed);
  }
  if (paused_changed) {
    const UiSpan step(dispatcher, L"ShowProcessesState paused layout");
    static_cast<void>(ShowWindow(paused_, paused ? SW_SHOW : SW_HIDE));
    Layout();
  }
  {
    const UiSpan step(dispatcher, L"ShowProcessesState dialogs");
    dialogs_.ShowState(state);
  }
  {
    const UiSpan step(dispatcher, L"ShowProcessesState lower pane");
    FollowSelection();
  }
  {
    const UiSpan step(dispatcher, L"ShowProcessesState counters");
    ShowCounters();
  }
  const UiSpan step(dispatcher, L"ShowProcessesState UpdateCounts");
  UpdateCounts();
}

void MainWindow::ShowProcessesMenus(const controllers::ProcessesState& state,
                                    bool column_sets_changed) {
  const bool paused = state.updates == controllers::UpdateMode::kPaused;
  using controllers::ProcessCommand;
  const auto& on = state.enablement;
  SetMenuItem(CommandId::kRefreshNow, on.enabled(ProcessCommand::kRefreshNow), std::nullopt);
  SetMenuItem(CommandId::kPauseUpdates, on.enabled(ProcessCommand::kPauseUpdates), paused);
  SetMenuItem(CommandId::kProcessTree, on.enabled(ProcessCommand::kProcessTree),
              state.order.layout == snapshot::ProcessLayout::kTree);
  SetMenuItem(CommandId::kShowPseudoRows, on.enabled(ProcessCommand::kPseudoRows),
              state.show_pseudo_rows);
  SetTool(CommandId::kPauseUpdates, on.enabled(ProcessCommand::kPauseUpdates));
  static_cast<void>(SendMessageW(toolbar_, TB_CHECKBUTTON, Id(CommandId::kPauseUpdates),
                                 MakeLParam(paused ? TRUE : FALSE, 0)));
  SetMenuItem(CommandId::kColumns, on.enabled(ProcessCommand::kColumns), std::nullopt);
  SetMenuItem(CommandId::kSaveColumnSet, on.enabled(ProcessCommand::kColumnSets), std::nullopt);
  SetMenuItem(CommandId::kOrganizeColumnSets, on.enabled(ProcessCommand::kColumnSets),
              std::nullopt);
  SetMenuItem(CommandId::kHighlightColors, on.enabled(ProcessCommand::kHighlights), std::nullopt);
  SetMenuItem(CommandId::kHeatmap, on.enabled(ProcessCommand::kHeatmap), state.heatmap);
  SetMenuItem(CommandId::kShowLowerPane, on.enabled(ProcessCommand::kLowerPane), state.lower_pane);
  SetMenuItem(CommandId::kLowerHandles, on.enabled(ProcessCommand::kLowerPane),
              state.lower_view == services::LowerView::kHandles);
  SetMenuItem(CommandId::kLowerModules, on.enabled(ProcessCommand::kLowerPane),
              state.lower_view == services::LowerView::kModules);
  // Until the thread list exists.
  SetMenuItem(CommandId::kLowerThreads, false, false);
  for (std::size_t i = 0; i < services::kUpdateIntervals.size(); ++i) {
    SetMenuItem(static_cast<CommandId>(Id(CommandId::kInterval1) + i),
                on.enabled(ProcessCommand::kInterval),
                state.interval == services::kUpdateIntervals.at(i));
  }
  if (column_sets_changed) {
    constexpr int kFixedItems = 2;  // Save and Organize.
    while (GetMenuItemCount(column_sets_) > kFixedItems &&
           DeleteMenu(column_sets_, kFixedItems, MF_BYPOSITION) != FALSE) {
    }
    if (!state.column_sets.empty()) {
      static_cast<void>(AppendMenuW(column_sets_, MF_SEPARATOR, 0, nullptr));
    }
    for (std::size_t i = 0; i < state.column_sets.size(); ++i) {
      static_cast<void>(AppendMenuW(column_sets_, MF_STRING, Id(CommandId::kColumnSet1) + i,
                                    MenuTextOf(state.column_sets.at(i).name).c_str()));
    }
  }
}

void MainWindow::CreateCounters() {
  // SS_NOTIFY: without it a static control passes the pointer's messages on, and its tooltip would
  // see none.
  counters_ = CreateWindowExW(
      0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE | SS_NOTIFY,
      0, 0, 0, 0, hwnd(), nullptr, GetModuleHandleW(nullptr), nullptr);
  ShowCounters();
}

void MainWindow::ShowCounters() {
  const controllers::SystemFigure& cpu = processes_state_.cpu;
  const controllers::SystemFigure& commit = processes_state_.commit;
  const std::wstring text = std::format(L"{}  {}", FigureText(IDS_STATUS_CPU, cpu, 1),
                                        FigureText(IDS_STATUS_COMMIT, commit, 0));
  if (text != counters_text_) {
    const UiSpan step(*context_.dialogs.dispatcher, L"counters text");
    static_cast<void>(SetWindowTextW(counters_, text.c_str()));
    counters_text_ = text;
  }
  std::wstring reasons =
      cpu.error.empty() ? std::wstring() : Format(IDS_STATUS_CPU_ERROR, cpu.error);
  if (!commit.error.empty()) {
    reasons.append(reasons.empty() ? L"" : L"; ")
        .append(Format(IDS_STATUS_COMMIT_ERROR, commit.error));
  }
  if (counters_tip_ != nullptr || !reasons.empty()) {
    const UiSpan step(*context_.dialogs.dispatcher, L"counters tooltip");
    ShowCountersTip(std::move(reasons));
  }
}

void MainWindow::ShowCountersTip(std::wstring reasons) {
  TTTOOLINFOW tool = CountersTool(counters_, reasons);  // An empty tip does not show.
  UINT message = TTM_UPDATETIPTEXTW;
  if (counters_tip_ == nullptr) {
    counters_tip_ =
        CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP, 0, 0, 0,
                        0, hwnd(), nullptr, GetModuleHandleW(nullptr), nullptr);
    context_.dialogs.theme->ApplyTooltip(counters_tip_);
    message = TTM_ADDTOOLW;
  }
  static_cast<void>(SendMessageW(counters_tip_, message, 0, std::bit_cast<LPARAM>(&tool)));
}

bool MainWindow::FocusTakes(const MSG& message) {
  if (message.message != WM_KEYDOWN && message.message != WM_KEYUP) {
    return false;
  }
  // Ctrl+H is a text field's backspace.
  const bool backspace = message.wParam == L'H' && GetKeyState(VK_CONTROL) < 0;
  if (message.wParam != VK_SPACE && !backspace) {
    return false;
  }
  const LRESULT code = SendMessageW(message.hwnd, WM_GETDLGCODE, 0, 0);
  return (code & (backspace ? DLGC_HASSETSEL : DLGC_HASSETSEL | DLGC_BUTTON)) != 0;
}

bool MainWindow::RepeatsShortcut(const MSG& message) {
  constexpr LPARAM kWasDown = LPARAM{1} << 30U;  // WM_KEYDOWN: the key was down before.
  if (message.message != WM_KEYDOWN || (message.lParam & kWasDown) == 0) {
    return false;
  }
  const bool control = GetKeyState(VK_CONTROL) < 0;
  return std::ranges::any_of(detail::kShortcuts, [&message, control](const ACCEL& shortcut) {
    return shortcut.key == message.wParam && ((shortcut.fVirt & FCONTROL) != 0) == control;
  });
}

}  // namespace qi::ui
