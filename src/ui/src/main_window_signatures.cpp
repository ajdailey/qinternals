// The main window's part of the signature checks: the signature options, Verify Signature of the
// lists' menus, and the list of running tasks in the status row.

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "qi/controllers/signatures_controller.h"
#include "qi/controllers/tasks.h"
#include "qi/ui/main_window.h"
#include "qi/ui/report_list.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

using controllers::RunningTask;
using controllers::SignatureCommand;
using controllers::TaskKind;

// The command that stops `task`, with its figures.
[[nodiscard]] std::wstring TaskText(const RunningTask& task) {
  switch (task.kind) {
    case TaskKind::kHandleSearch:
      return Format(IDS_TASK_HANDLES, task.done, task.total);
    case TaskKind::kModuleSearch:
      return task.total > 0 ? Format(IDS_TASK_MODULES_CHECKED, task.done, task.total)
                            : Text(IDS_TASK_MODULES);
    case TaskKind::kVerifySignature:
      return Text(IDS_TASK_VERIFY);
    case TaskKind::kProcessFiles:
      return Format(task.signatures ? IDS_TASK_PROCESS_SIGNATURES : IDS_TASK_PROCESS_FILES,
                    task.left);
    case TaskKind::kModuleFiles:
      return Format(IDS_TASK_MODULE_SIGNATURES, task.left);
  }
  return {};
}

}  // namespace

void MainWindow::AttachSignatures(controllers::SignaturesController& signatures) {
  signatures_ = &signatures;
  const auto enabled = [this] {
    return signatures_state_.enablement.enabled(SignatureCommand::kVerifySignature);
  };
  processes_page_.SetVerifyEnabled(enabled);
  modules_page_.SetVerifyEnabled(enabled);
  modules_pane_.SetVerifyEnabled(enabled);
}

bool MainWindow::OnSignaturesCommand(CommandId id) {
  if (signatures_ == nullptr) {
    return false;
  }
  switch (id) {
    case CommandId::kVerifySignatures:
      signatures_->ToggleVerify();
      return true;
    case CommandId::kCheckOnline:
      signatures_->ToggleOnline();
      return true;
    default:
      return false;
  }
}

void MainWindow::ShowSignaturesState(const controllers::SignaturesState& state) {
  signatures_state_ = state;
  const auto& on = state.enablement;
  SetMenuItem(CommandId::kVerifySignatures, on.enabled(SignatureCommand::kVerifySignatures),
              state.options.verify);
  SetMenuItem(CommandId::kCheckOnline, on.enabled(SignatureCommand::kCheckOnline),
              state.options.online);
  UpdateCounts();
}

std::vector<RunningTask> MainWindow::Tasks() const {
  return controllers::RunningTasks(handles_state_, modules_state_, signatures_state_,
                                   processes_state_, process_modules_state_);
}

void MainWindow::ShowTaskCount() {
  const std::size_t count = Tasks().size();
  if (count == tasks_shown_) {
    return;
  }
  tasks_shown_ = count;
  if (count > 0) {
    static_cast<void>(SetWindowTextW(background_, Format(IDS_STATUS_BACKGROUND, count).c_str()));
  } else if (GetFocus() == background_) {
    static_cast<void>(SetFocus(tabs_));  // The focus moves on, so Tab keeps working.
  }
  if (((GetWindowLongPtrW(background_, GWL_STYLE) & WS_VISIBLE) != 0) != (count > 0)) {
    static_cast<void>(ShowWindow(background_, count > 0 ? SW_SHOWNA : SW_HIDE));
    LayoutStatusRow();  // The notice takes the button's place while it hides.
  }
}

void MainWindow::ShowTasksMenu() {
  std::vector<ContextItem> items;
  for (const RunningTask& task : Tasks()) {
    items.push_back(
        {.task = L"Stop task", .run = [this, task] { StopTask(task); }, .label = TaskText(task)});
  }
  if (items.empty()) {
    return;
  }
  RECT button{};
  static_cast<void>(GetWindowRect(background_, &button));
  ShowContextMenu(*context_.dialogs.dispatcher, hwnd(), {.x = button.left, .y = button.top}, items);
}

void MainWindow::StopTask(const RunningTask& task) {
  // The task can have ended while the menu was open, and another of its kind begun.
  const std::vector<RunningTask> running = Tasks();
  if (signatures_ == nullptr || !Accepting() ||
      std::ranges::none_of(running, [&task](const RunningTask& now) {
        return now.kind == task.kind && now.number == task.number;
      })) {
    return;
  }
  switch (task.kind) {
    case TaskKind::kHandleSearch:
      handles_->Cancel();
      break;
    case TaskKind::kModuleSearch:
      modules_->Cancel();
      break;
    case TaskKind::kVerifySignature:
      signatures_->Cancel();
      break;
    case TaskKind::kProcessFiles:
      processes_->StopFiles();
      break;
    case TaskKind::kModuleFiles:
      process_modules_->StopFiles();
      break;
  }
}

}  // namespace qi::ui
