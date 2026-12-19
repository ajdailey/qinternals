// The main window's part of Options > Symbols: its command, and the state's menu item and busy
// count. The dialog is SymbolsWindow's.

#include <windows.h>

#include <optional>

#include "qi/controllers/symbols_controller.h"
#include "qi/ui/main_window.h"

namespace qi::ui {

void MainWindow::AttachSymbols(controllers::SymbolsController& symbols) {
  symbols_controller_ = &symbols;
  symbols_.Attach(symbols);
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
