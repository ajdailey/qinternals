#include "qi/controllers/tasks.h"

#include <vector>

#include "qi/controllers/handles_controller.h"
#include "qi/controllers/modules_controller.h"
#include "qi/controllers/process_modules_controller.h"
#include "qi/controllers/processes_controller.h"
#include "qi/controllers/signatures_controller.h"

namespace qi::controllers {

std::vector<RunningTask> RunningTasks(const HandlesState& handles, const ModulesState& modules,
                                      const SignaturesState& signatures,
                                      const ProcessesState& processes,
                                      const ProcessModulesState& process_modules) {
  std::vector<RunningTask> tasks;
  if (handles.search == SearchState::kSearching) {
    tasks.push_back({.kind = TaskKind::kHandleSearch,
                     .done = handles.done,
                     .total = handles.total,
                     .number = handles.search_number});
  }
  if (modules.search == SearchState::kSearching) {
    tasks.push_back({.kind = TaskKind::kModuleSearch,
                     .done = modules.checks.checked,
                     .total = modules.checks.files,
                     .number = modules.search_number});
  }
  if (signatures.checking) {
    tasks.push_back({.kind = TaskKind::kVerifySignature, .number = signatures.check_number});
  }
  if (processes.files_left > 0) {
    tasks.push_back({.kind = TaskKind::kProcessFiles,
                     .left = processes.files_left,
                     .signatures = processes.checks_signatures});
  }
  if (process_modules.files_left > 0) {
    tasks.push_back(
        {.kind = TaskKind::kModuleFiles, .left = process_modules.files_left, .signatures = true});
  }
  return tasks;
}

}  // namespace qi::controllers
