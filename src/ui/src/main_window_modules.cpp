// The main window's part of the Modules tab: making its page, the Handles tab's Modules button,
// what the status row counts of its state, and Open File Location. The page is ModulesPage.

#include <windows.h>

#include <string>

#include "qi/common/log_sink.h"
#include "qi/controllers/modules_controller.h"
#include "qi/controllers/shell_controller.h"
#include "qi/services/handle_service.h"
#include "qi/ui/main_window.h"
#include "qi/ui/module_cells.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {

HWND MainWindow::CreateModulesPage() {
  const UiTask timed(*context_.dialogs.dispatcher, L"create Modules page");
  if (!modules_page_.Create(hwnd(), metrics_.font.get())) {
    context_.dialogs.dispatcher->log().Write(LogLevel::kWarn, L"ui",
                                             L"the Modules page was not made: its tab stays empty");
    return nullptr;
  }
  AdoptSearchPage(modules_page_);
  return modules_page_.hwnd();
}

void MainWindow::FindInModules(const services::HandleQuery& query) {
  if (modules_ == nullptr) {
    return;
  }
  SelectTab(kModulesTab);
  modules_->SearchFor(query.pattern, query.regex);
  DeferFocusFind(modules_page_);
}

void MainWindow::ShowModulesState(const controllers::ModulesState& state) {
  modules_state_ = state;
  UpdateCounts();
}

FileLocationAction MainWindow::FileLocation() {
  return {
      .enabled =
          [this] {
            return shell_state_.enablement.enabled(controllers::ShellCommand::kOpenFileLocation);
          },
      .open =
          [this](const std::wstring& file) {
            if (shell_ != nullptr) {
              shell_->OpenFileLocation(file);
            }
          }};
}

}  // namespace qi::ui
