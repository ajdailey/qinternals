// The main window's part of the Handles tab and the lower pane: making their views, their commands
// from the menu, the toolbar and the shortcuts, what the menu shows of their state, and the lower
// pane's controllers following the Processes tab. The views are HandlesPage, HandlesPane and
// ModulesPane.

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
#include "qi/services/settings_service.h"
#include "qi/ui/icons.h"
#include "qi/ui/lower_pane.h"
#include "qi/ui/main_window.h"
#include "qi/ui/metrics.h"
#include "qi/ui/search_page.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {

HWND MainWindow::CreateHandlesPage() {
  const UiTask timed(*context_.dialogs.dispatcher, L"create Handles page");
  if (!handles_page_.Create(hwnd(), metrics_.font.get())) {
    context_.dialogs.dispatcher->log().Write(LogLevel::kWarn, L"ui",
                                             L"the Handles page was not made: its tab stays empty");
    return nullptr;
  }
  AdoptSearchPage(handles_page_);
  return handles_page_.hwnd();
}

void MainWindow::AdoptSearchPage(SearchPage& page) {
  // First: SetMetrics builds one image list.
  ApplyPageIcons(page, context_.dialogs.theme->dark());
  page.SetMetrics(metrics_);
  context_.dialogs.theme->ApplyChildren(page.hwnd());
  PlacePage(page.hwnd());  // Last: its size lays it out, once.
  Defer(L"search page names", [&page] { page.NameControls(); });
}

void MainWindow::PlaceLowerPane() {
  const bool modules = processes_state_.lower_view == services::LowerView::kModules;
  LowerPane& pane = modules ? static_cast<LowerPane&>(modules_pane_) : handles_pane_;
  bool& failed = modules ? modules_pane_failed_ : handles_pane_failed_;
  if (first_shown_ && processes_state_.lower_pane && pane.hwnd() == nullptr && !failed) {
    const UiTask timed(*context_.dialogs.dispatcher, L"create lower pane");
    if (pane.Create(processes_page_.hwnd())) {
      SetChildFonts(pane.hwnd(), metrics_.font.get());
      pane.SetMetrics(metrics_);
      ApplyListIcons(context_.dialogs.theme->dark());
      context_.dialogs.theme->ApplyChildren(pane.hwnd());
      Defer(L"lower pane names", [&pane] { pane.NameControls(); });
    } else {
      failed = true;
      context_.dialogs.dispatcher->log().Write(LogLevel::kWarn, L"ui",
                                               L"the lower pane was not made");
    }
  }
  // A pane that failed gives its share back to the list.
  processes_page_.SetLowerPane(pane.hwnd(), processes_state_.lower_pane && !failed);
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
        DeferFocusFind(handles_page_);
      }
      return true;
    case CommandId::kShowNtPaths: {
      // Every handle and module view shows the same form.
      const bool nt_paths = !handles_state_.nt_paths;
      handles_->SetNtPaths(nt_paths);
      process_handles_->SetNtPaths(nt_paths);
      modules_->SetNtPaths(nt_paths);
      process_modules_->SetNtPaths(nt_paths);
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

void MainWindow::DeferFocusFind(SearchPage& page) {
  Defer(L"focus Find", [this, &page, request = ++find_focus_] {
    if (request == find_focus_ && Accepting() && IsWindowEnabled(hwnd()) != FALSE) {
      page.FocusFind();
    }
  });
}

void MainWindow::ApplyPageIcons(SearchPage& page, bool dark) {
  if (page.hwnd() == nullptr) {
    return;  // Not made yet: it takes its icons when it is.
  }
  if (&page != &handles_page_) {
    page.SetIcons(icons_->Icon(UiIcon::kProgram, dark), {});
    return;
  }
  std::array<HICON, kHandleIconCount> types{};
  for (std::size_t i = 0; i < types.size(); ++i) {
    types.at(i) =
        icons_->Icon(static_cast<UiIcon>(static_cast<std::size_t>(UiIcon::kHandleFile) + i), dark);
  }
  page.SetIcons(icons_->Icon(UiIcon::kProgram, dark), types);
}

void MainWindow::ApplyListIcons(bool dark) {
  ApplyPageIcons(handles_page_, dark);
  ApplyPageIcons(modules_page_, dark);
  if (network_page_.hwnd() != nullptr) {
    network_page_.SetProgramIcon(icons_->Icon(UiIcon::kProgram, dark));
  }
  if (handles_pane_.hwnd() != nullptr) {
    handles_pane_.SetTypeImages(icons_->HandleImages(dark));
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
    process_modules_->SetRefreshInterval(processes_state_.interval);
    process_modules_->Follow(processes_state_.selection, processes_state_.snapshot,
                             processes_state_.selected_virtual_size);
  }
  const UiSpan step(dispatcher, L"lower pane views");
  ShowBoundViews();
}

void MainWindow::ShowBoundViews() {
  if (handles_ == nullptr) {
    return;
  }
  // View-bound work pauses while its view does not show.
  processes_->SetMinimized(minimized_);
  handles_->SetVisible(!minimized_ && tab_ == kHandlesTab);
  modules_->SetVisible(!minimized_ && tab_ == kModulesTab);
  network_->SetVisible(!minimized_ && tab_ == kNetworkTab);
  const bool pane = !minimized_ && tab_ == kProcessesTab && processes_state_.lower_pane;
  process_handles_->SetVisible(pane &&
                               processes_state_.lower_view == services::LowerView::kHandles);
  process_modules_->SetVisible(pane &&
                               processes_state_.lower_view == services::LowerView::kModules);
}

}  // namespace qi::ui
