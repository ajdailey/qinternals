#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/controllers/controller_base.h"
#include "qi/controllers/handles_controller.h"
#include "qi/controllers/selection_query.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {

// Every command of the lower pane's Modules view, in its enablement table
// (process_modules_controller.cpp).
enum class ProcessModuleCommand : std::uint8_t {
  kCopyPath,  // The Module context menu's Copy Path.
};
inline constexpr std::size_t kProcessModuleCommandCount = 1;

using ProcessModuleEnablement = Enablement<ProcessModuleCommand, kProcessModuleCommandCount>;

// The model state of the lower pane's Modules view, which it renders.
struct ProcessModulesState {
  std::optional<ProcessKey> process;  // The process the rows are of, or are about to be.
  bool nt_paths = false;              // Rows show their NT path instead of the drive form.
  SearchState search = SearchState::kIdle;
  std::size_t found = 0;  // Modules shown.
  std::wstring failure;
  std::optional<std::chrono::system_clock::time_point> taken;  // The snapshot of the rows.
  std::size_t background_count = 0;
  ProcessModuleEnablement enablement;

  friend bool operator==(const ProcessModulesState&, const ProcessModulesState&) = default;
};

// The lower pane's Modules view as its controller drives it. Called on the controller thread only.
class ProcessModulesView {
 public:
  ProcessModulesView() = default;
  ProcessModulesView(const ProcessModulesView&) = delete;
  ProcessModulesView& operator=(const ProcessModulesView&) = delete;
  ProcessModulesView(ProcessModulesView&&) = delete;
  ProcessModulesView& operator=(ProcessModulesView&&) = delete;
  virtual ~ProcessModulesView() = default;

  // The rows to show, by base: immutable, shared. Empty for no process.
  virtual void ShowRows(const std::shared_ptr<const std::vector<services::FoundModule>>& rows) = 0;
  // Called when any field of the state changes.
  virtual void ShowState(const ProcessModulesState& state) = 0;
};

// The lower pane's Modules controller: the images and mapped views of the selected process, or the
// one row saying why they could not be read, through ModuleService::Search. View-bound and
// continuous: a query runs when SelectionQuery says one is due, with the process's virtual size as
// the change mark: mapping or unmapping a module changes it (Assumed; ModuleSnapshotTest measures
// the mapping), and an idle process keeps it. Where the process list has no virtual size (the
// Toolhelp32 list), every snapshot counts as a change. A change of process cancels the query in
// flight. The rows of a query replace the shown ones when it completes; those of another process
// with the same PID (a reuse) are left out. Confined to the controller thread; the service and
// `view` outlive it.
class ProcessModulesController final : public ControllerBase {
 public:
  ProcessModulesController(services::ModuleService& service, ProcessModulesView& view);
  ProcessModulesController(const ProcessModulesController&) = delete;
  ProcessModulesController& operator=(const ProcessModulesController&) = delete;
  ProcessModulesController(ProcessModulesController&&) = delete;
  ProcessModulesController& operator=(ProcessModulesController&&) = delete;
  ~ProcessModulesController();

  // Shows the initial state.
  void Start();
  // Shutdown step 1: every command disabled, the query canceled, and no result applied from here
  // on. Idempotent. Publishes last.
  void Stop();

  // View input: the selected process, the number of the process snapshot the list shows
  // (ProcessesState::snapshot) and the process's virtual size in it (selected_virtual_size).
  void Follow(std::optional<ProcessKey> process, std::uint64_t snapshot,
              std::optional<std::uint64_t> virtual_size);
  // View input: whether the pane shows its Modules view.
  void SetVisible(bool visible);
  void SetNtPaths(bool nt_paths);

  [[nodiscard]] const ProcessModulesState& state() const noexcept { return published_; }

 private:
  // Starts a query when one is due.
  void Update();
  void StartQuery(const ProcessKey& process);
  void OnDone(std::uint64_t generation, Result<services::ModuleSearchResult> result);
  void ShowNoRows();
  void Publish();

  services::ModuleService& service_;
  ProcessModulesView& view_;
  SelectionQuery selection_;
  bool nt_paths_ = false;
  std::size_t found_ = 0;
  SearchState search_ = SearchState::kIdle;
  std::wstring failure_;
  std::optional<std::chrono::system_clock::time_point> taken_;
  services::Ticket ticket_;
  ProcessModulesState published_;
};

}  // namespace qi::controllers
