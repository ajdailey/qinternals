#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/controllers/controller_base.h"
#include "qi/controllers/handles_controller.h"
#include "qi/query/regex_error.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {

// Every command of qi modules, in its enablement table (modules_controller.cpp).
enum class ModuleCommand : std::uint8_t {
  kSearch,
  kCancel,
  kPattern,  // The name or path filter.
  kRegex,    // The pattern is a regular expression.
  kNtPaths,  // Rows show NT paths.
  kProcess,  // The processes a search lists (qi modules -p).
};
inline constexpr std::size_t kModuleCommandCount = 6;

using ModuleEnablement = Enablement<ModuleCommand, kModuleCommandCount>;

// The model state a modules view renders.
struct ModulesState {
  services::ModuleQuery query;
  bool nt_paths = false;
  std::optional<query::RegexError> pattern_error;
  SearchState search = SearchState::kIdle;
  std::size_t found = 0;                          // Rows.
  std::size_t processes = 0;                      // Processes the last search read.
  std::vector<services::ModuleFailure> failures;  // Processes whose region walk failed.
  std::wstring failure;                           // Why the search failed.
  std::optional<std::chrono::system_clock::time_point> taken;
  std::size_t busy_count = 0;
  ModuleEnablement enablement;

  friend bool operator==(const ModulesState&, const ModulesState&) = default;
};

// The modules list as its controller drives it. Called on the controller thread only.
class ModulesView {
 public:
  ModulesView() = default;
  ModulesView(const ModulesView&) = delete;
  ModulesView& operator=(const ModulesView&) = delete;
  ModulesView(ModulesView&&) = delete;
  ModulesView& operator=(ModulesView&&) = delete;
  virtual ~ModulesView() = default;

  // The rows of the search that completed, by PID, then base.
  virtual void ShowRows(const std::shared_ptr<const std::vector<services::FoundModule>>& rows) = 0;
  // Called when any field of the state changes.
  virtual void ShowState(const ModulesState& state) = 0;
};

// The controller of a modules list: holds the query, validates the pattern as it changes
// (ModuleService::CheckPattern) and runs one busy search at a time. A search started while one
// runs cancels it, and the older search's result is dropped. Confined to the controller thread;
// the service and `view` outlive it.
class ModulesController final : public ControllerBase {
 public:
  ModulesController(services::ModuleService& service, ModulesView& view);
  ModulesController(const ModulesController&) = delete;
  ModulesController& operator=(const ModulesController&) = delete;
  ModulesController(ModulesController&&) = delete;
  ModulesController& operator=(ModulesController&&) = delete;
  ~ModulesController();

  // Shows the initial state.
  void Start();
  // Shutdown step 1: every command disabled, the search canceled, and no result applied from here
  // on. Idempotent. Publishes last.
  void Stop();

  // Commands; each does nothing while its enablement is off.
  void Search();
  void Cancel();
  void SetPattern(std::wstring pattern);
  void SetRegex(bool regex);
  void SetNtPaths(bool nt_paths);
  // One process by PID, or the processes whose name starts with `name`; neither lists every
  // process.
  void SetProcess(std::optional<std::uint32_t> pid, std::wstring name);

  [[nodiscard]] const ModulesState& state() const noexcept { return published_; }

  // What the enablement rules (modules_controller.cpp) read.
  struct EnablementInputs {
    bool stopped = false;
    bool searching = false;
    bool pattern_valid = true;
  };

 private:
  void OnDone(std::uint64_t generation, Result<services::ModuleSearchResult> result);
  void CheckPattern();
  [[nodiscard]] bool Enabled(ModuleCommand command) const;
  [[nodiscard]] EnablementInputs CurrentInputs() const;
  void Publish();

  services::ModuleService& service_;
  ModulesView& view_;
  services::ModuleQuery query_;
  bool nt_paths_ = false;
  std::optional<query::RegexError> pattern_error_;
  SearchState search_ = SearchState::kIdle;
  std::shared_ptr<const std::vector<services::FoundModule>> rows_;
  std::size_t processes_ = 0;
  std::vector<services::ModuleFailure> failures_;
  std::wstring failure_;
  std::optional<std::chrono::system_clock::time_point> taken_;
  services::Ticket ticket_;
  ModulesState published_;
};

}  // namespace qi::controllers
