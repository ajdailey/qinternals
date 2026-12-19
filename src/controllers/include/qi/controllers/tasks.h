#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace qi::controllers {

struct HandlesState;
struct ModulesState;
struct ProcessesState;
struct ProcessModulesState;
struct SignaturesState;

// The background work the status bar counts and lists, each with Stop. The order is the list's.
enum class TaskKind : std::uint8_t {
  kHandleSearch,  // Also an Auto-refresh.
  kModuleSearch,  // Likewise; with its checks.
  kVerifySignature,
  kProcessFiles,  // The files of the Processes tab's rows.
  kModuleFiles,   // Those of the lower pane's Modules view.
};

// One running task. `done` of `total` files or handles; a total of 0 says nothing.
struct RunningTask {
  TaskKind kind = TaskKind::kHandleSearch;
  std::size_t done = 0;
  std::size_t total = 0;
  std::size_t left = 0;     // Files, where the total is not known.
  bool signatures = false;  // Some of those wait for a signature check.
  // Which search or check of its kind: a Stop for one that ended stops no later one. 0 for the
  // file tasks, which go on.
  std::uint64_t number = 0;

  friend bool operator==(const RunningTask&, const RunningTask&) = default;
};

// What runs now, from the controllers' states. Reads that last a moment (a lower pane query, the
// app mode) are not tasks.
[[nodiscard]] std::vector<RunningTask> RunningTasks(const HandlesState& handles,
                                                    const ModulesState& modules,
                                                    const SignaturesState& signatures,
                                                    const ProcessesState& processes,
                                                    const ProcessModulesState& process_modules);

}  // namespace qi::controllers
