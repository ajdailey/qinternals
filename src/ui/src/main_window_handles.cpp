// The main window's part of the Handles tab and the lower pane: making their views, their commands
// from the menu, the toolbar and the shortcuts, what the menu shows of their state, and the lower
// pane's controller following the Processes tab. The views are HandlesPage and LowerPane.

#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <initializer_list>

#include "main_window_parts.h"
#include "qi/common/log_sink.h"
#include "qi/controllers/handles_controller.h"
#include "qi/controllers/shell_controller.h"
#include "qi/ui/icons.h"
#include "qi/ui/main_window.h"
#include "qi/ui/metrics.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {

HWND MainWindow::CreateHandlesPage() {
  const UiTask timed(*context_.dialogs.dispatcher, L"create Handles page");
  if (!handles_page_.Create(hwnd())) {
    context_.dialogs.dispatcher->log().Write(LogLevel::kWarn, L"ui",
                                             L"the Handles page was not made: its tab stays empty");
    return nullptr;
  }
  const HWND page = handles_page_.hwnd();
  // After the Processes page, so after the tab strip and the banner in the Tab order.
  static_cast<void>(
      SetWindowPos(page, pages_.front(), 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE));
  SetChildFonts(page, metrics_.font.get());
  ApplyHandleIcons(context_.dialogs.theme->dark());  // First: SetMetrics builds one image list.
  handles_page_.SetMetrics(metrics_);
  context_.dialogs.theme->ApplyChildren(page);
  Defer(L"Handles page names", [this] { handles_page_.NameControls(); });
  return page;
}

void MainWindow::PlaceLowerPane() {
  if (first_shown_ && processes_state_.lower_pane && lower_pane_.hwnd() == nullptr &&
      !lower_pane_failed_) {
    const UiTask timed(*context_.dialogs.dispatcher, L"create lower pane");
    if (lower_pane_.Create(processes_page_.hwnd())) {
      SetChildFonts(lower_pane_.hwnd(), metrics_.font.get());
      lower_pane_.SetMetrics(metrics_);
      ApplyHandleIcons(context_.dialogs.theme->dark());
      context_.dialogs.theme->ApplyChildren(lower_pane_.hwnd());
      Defer(L"lower pane names", [this] { lower_pane_.NameControls(); });
    } else {
      lower_pane_failed_ = true;
      context_.dialogs.dispatcher->log().Write(LogLevel::kWarn, L"ui",
                                               L"the lower pane was not made");
    }
  }
  // A pane that failed gives its share back to the list.
  processes_page_.SetLowerPane(lower_pane_.hwnd(),
                               processes_state_.lower_pane && !lower_pane_failed_);
}

void MainWindow::AddHandlesMenus(HMENU bar) {
  const HMENU view = GetSubMenu(bar, GetMenuItemCount(bar) - 1);  // The last one attached.
  const auto popup = [](std::initializer_list<CommandId> items) {
    wil::unique_hmenu menu(CreatePopupMenu());
    for (const CommandId id : items) {
      if (menu) {
        const auto item = std::ranges::find(detail::kMenuItems, id, &detail::MenuItem::id);
        static_cast<void>(
            AppendMenuW(menu.get(), MF_STRING, detail::Id(id), Text(item->text).c_str()));
      }
    }
    return menu;
  };
  // The parent owns a submenu once the insert succeeds.
  const auto insert = [](HMENU parent, UINT position, wil::unique_hmenu submenu, int name) {
    if (submenu && InsertMenuW(parent, position, MF_BYPOSITION | MF_POPUP,
                               std::bit_cast<UINT_PTR>(submenu.get()), Text(name).c_str()) != 0) {
      static_cast<void>(submenu.release());
    }
  };
  // View: Show Lower Pane and Lower Pane first.
  const auto& show =
      *std::ranges::find(detail::kMenuItems, CommandId::kShowLowerPane, &detail::MenuItem::id);
  static_cast<void>(InsertMenuW(view, 0, MF_BYPOSITION | MF_STRING, detail::Id(show.id),
                                Text(show.text).c_str()));
  insert(view, 1,
         popup({CommandId::kLowerHandles, CommandId::kLowerModules, CommandId::kLowerThreads}),
         IDS_MENU_LOWER_PANE);
  // Find after View: the bar holds File and View so far.
  insert(bar, static_cast<UINT>(GetMenuItemCount(bar)), popup({CommandId::kFindHandle}),
         IDS_MENU_FIND);
}

bool MainWindow::OnHandlesCommand(CommandId id) {
  if (handles_ == nullptr) {
    return false;
  }
  switch (id) {
    case CommandId::kFindHandle:
      if (shell_state_.enablement.enabled(controllers::ShellCommand::kFindHandle)) {
        SelectTab(kHandlesTab);
        handles_page_.FocusFind();
      }
      return true;
    case CommandId::kShowNtPaths: {
      // Every handle view shows the same form.
      const bool nt_paths = !handles_state_.nt_paths;
      handles_->SetNtPaths(nt_paths);
      process_handles_->SetNtPaths(nt_paths);
      return true;
    }
    default:
      return false;
  }
}

void MainWindow::ShowHandlesState(const controllers::HandlesState& state) {
  const bool menus_changed =
      state.nt_paths != handles_state_.nt_paths || state.enablement != handles_state_.enablement;
  handles_state_ = state;
  if (menus_changed) {
    SetMenuItem(CommandId::kShowNtPaths,
                state.enablement.enabled(controllers::HandleCommand::kNtPaths), state.nt_paths);
  }
  UpdateCounts();
}

void MainWindow::ApplyHandleIcons(bool dark) {
  std::array<HICON, kHandleIconCount> types{};
  for (std::size_t i = 0; i < types.size(); ++i) {
    types.at(i) =
        icons_->Icon(static_cast<UiIcon>(static_cast<std::size_t>(UiIcon::kHandleFile) + i), dark);
  }
  // A view not made yet takes its icons when it is.
  if (handles_page_.hwnd() != nullptr) {
    handles_page_.SetIcons(icons_->Icon(UiIcon::kProgram, dark), types);
  }
  if (lower_pane_.hwnd() != nullptr) {
    lower_pane_.SetTypeImages(icons_->HandleImages(dark));
  }
}

void MainWindow::FollowSelection() {
  Win32Dispatcher& dispatcher = *context_.dialogs.dispatcher;
  {
    const UiSpan step(dispatcher, L"lower pane place");
    PlaceLowerPane();
  }
  if (process_handles_ != nullptr) {
    const UiSpan step(dispatcher, L"lower pane follow");
    process_handles_->Follow(processes_state_.selection, processes_state_.snapshot,
                             processes_state_.selected_handles);
  }
  const UiSpan step(dispatcher, L"lower pane views");
  ShowHandleViews();
}

void MainWindow::ShowHandleViews() {
  if (handles_ == nullptr) {
    return;
  }
  // View-bound work pauses while its view does not show (layout "Background work").
  handles_->SetVisible(!minimized_ && tab_ == kHandlesTab);
  process_handles_->SetVisible(!minimized_ && tab_ == kProcessesTab && processes_state_.lower_pane);
}

}  // namespace qi::ui
