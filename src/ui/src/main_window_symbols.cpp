// The main window's part of Options > Symbols: the Options menu, its command, and the state's menu
// item and busy count. The dialog is SymbolsWindow's.

#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <optional>

#include "main_window_parts.h"
#include "qi/controllers/symbols_controller.h"
#include "qi/ui/main_window.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {

void MainWindow::AttachSymbols(controllers::SymbolsController& symbols) {
  symbols_controller_ = &symbols;
  symbols_.Attach(symbols);
}

void MainWindow::AddSymbolsMenu(HMENU bar) {
  wil::unique_hmenu menu(CreatePopupMenu());
  if (!menu) {
    return;
  }
  const auto item =
      std::ranges::find(detail::kMenuItems, CommandId::kSymbols, &detail::MenuItem::id);
  static_cast<void>(AppendMenuW(menu.get(), MF_STRING, detail::Id(CommandId::kSymbols),
                                Text(item->text).c_str()));
  // The bar owns the menu once the append succeeds.
  if (AppendMenuW(bar, MF_POPUP, std::bit_cast<UINT_PTR>(menu.get()),
                  Text(IDS_MENU_OPTIONS).c_str()) != 0) {
    static_cast<void>(menu.release());
  }
}

bool MainWindow::OnSymbolsCommand(CommandId id) {
  if (id != CommandId::kSymbols) {
    return false;
  }
  if (symbols_controller_ != nullptr) {
    symbols_controller_->Open();
  }
  return true;
}

void MainWindow::ShowSymbolsState(const controllers::SymbolsState& state) {
  SetMenuItem(CommandId::kSymbols, state.enablement.enabled(controllers::SymbolsCommand::kOpen),
              std::nullopt);
  UpdateCounts();
}

}  // namespace qi::ui
