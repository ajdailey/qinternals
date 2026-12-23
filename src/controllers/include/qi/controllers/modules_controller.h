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
#include "qi/controllers/file_facts_tracker.h"
#include "qi/controllers/handles_controller.h"
#include "qi/controllers/signatures_controller.h"
#include "qi/query/regex_error.h"
#include "qi/services/busy.h"
#include "qi/services/checked_file.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"
#include "qi/services/settings_service.h"
#include "qi/snapshot/file_facts_map.h"

namespace qi::controllers {

// Every command of the Modules tab and qi modules, in its enablement table
// (modules_controller.cpp).
enum class ModuleCommand : std::uint8_t {
  kSearch,
  kCancel,
  kPattern,         // The Find box: the name or path filter.
  kRegex,           // The .* toggle.
  kMappedViews,     // The Mapped views check box.
  kRelocatedOnly,   // The Relocated only check box.
  kVerify,          // The Verify check box: a search checks every file.
  kUnverifiedOnly,  // The Not verified only check box.
  kNtPaths,         // View > Show NT Paths.
  kProcess,         // The processes a search lists (qi modules -p).
  kRefresh,         // Refresh: the rows' query again.
  kAutoRefresh,     // The Auto-refresh interval.
  kSort,            // A column header click.
  kCopyPath,        // The Module context menu's Copy Path.
};
inline constexpr std::size_t kModuleCommandCount = 14;

using ModuleEnablement = Enablement<ModuleCommand, kModuleCommandCount>;

// What the Module context menu offers for one row.
struct ModuleRowCommands {
  bool copy_path = false;           // Not for a process whose modules could not be read.
  bool open_file_location = false;  // For a row with a file the shell can show.
  bool verify_signature = false;    // For a row with a file; without one the menu leaves it out.
};
[[nodiscard]] ModuleRowCommands CommandsOf(const services::FoundModule& row);

// The model state a modules view renders.
struct ModulesState {
  services::ModuleQuery query;
  bool nt_paths = false;  // Rows show their NT path instead of the drive form.
  std::optional<query::RegexError> pattern_error;
  bool verify = false;           // The next search checks the files.
  bool unverified_only = false;  // It then leaves out the rows with a plain verified signature.
  SearchState search = SearchState::kIdle;
  std::uint64_t search_number = 0;       // Of the last search started, for Stop in the task list.
  services::ModuleCheckProgress checks;  // Of the search in flight, with a check.
  // Verify Signature's results by row, which stand before the rows' own facts: never null.
  std::shared_ptr<const snapshot::FileFactsMap> checked =
      std::make_shared<const snapshot::FileFactsMap>();
  std::size_t found = 0;                          // Modules among the rows.
  std::size_t processes = 0;                      // Processes the last search read.
  std::vector<services::ModuleFailure> failures;  // Processes whose modules could not be read.
  services::SystemViewsNote system_views;         // Of the last search.
  std::wstring failure;                           // Why the search failed.
  std::optional<std::chrono::system_clock::time_point> taken;  // The snapshot of the rows.
  std::chrono::seconds auto_refresh{0};                        // One of kAutoRefreshIntervals.
  std::optional<services::ModuleOrder> order;                  // None: by PID, then base.
  std::size_t busy_count = 0;
  std::size_t background_count = 0;  // An Auto-refresh search in flight.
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

  // The rows of the search that completed, by PID, then base: immutable, shared. They replace the
  // rows shown and their order: `order` as ShowOrder's, or empty for the order of `rows`.
  virtual void ShowRows(const std::shared_ptr<const std::vector<services::FoundModule>>& rows,
                        const std::vector<std::uint32_t>& order) = 0;
  // The rows in the state's order: the index of each row shown, in display order.
  virtual void ShowOrder(const std::vector<std::uint32_t>& order) = 0;
  // Called when any field of the state changes.
  virtual void ShowState(const ModulesState& state) = 0;
};

// The controller of the Modules tab and qi modules: holds the query, validates the pattern as it
// changes (ModuleService::CheckPattern) and runs one search at a time. A search started while one
// runs cancels it, and the older search's result is dropped. The rows shown stay until a search
// completes, whose rows arrive sorted. Search and Refresh are busy. Auto-refresh runs the rows'
// query again every interval while the tab is visible and no search runs, and when the tab shows
// again; it is continuous. With Verify, a search checks every file, under the revocation option of
// the moment; turning that option off during one starts it again without the servers. An
// Auto-refresh asks no server and opens no file on a share: what it cannot answer from the kept
// verdicts shows as not checked. A replaced result is dropped through ModuleService::Discard.
// Confined to the controller thread; the service and `view` outlive it.
class ModulesController final : public ControllerBase {
 public:
  // `initial` is the query the Find bar starts with.
  // `signatures` runs Verify Signature; null where there is none (qi modules).
  ModulesController(services::ModuleService& service, ModulesView& view,
                    services::ModuleQuery initial = {}, SignaturesController* signatures = nullptr);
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
  // Search with another pattern: the Handles tab's Modules button.
  void SearchFor(std::wstring pattern, bool regex);
  void Cancel();
  void SetPattern(std::wstring pattern);
  void SetRegex(bool regex);
  void SetMappedViews(bool mapped_views);
  void SetRelocatedOnly(bool relocated_only);
  void SetVerify(bool verify);
  // Only while Verify is on.
  void SetUnverifiedOnly(bool unverified_only);
  // Verify Signature of `row`, one of the rows shown.
  void VerifySignature(const services::FoundModule& row);
  // The signature options, from SignaturesController.
  void SetSignatures(const services::SignatureOptions& options);
  void SetNtPaths(bool nt_paths);
  // One process by PID, or the processes whose name starts with `name`; neither lists every
  // process.
  void SetProcess(std::optional<std::uint32_t> pid, std::wstring name);
  // The query of the rows shown, again.
  void Refresh();
  // One of kAutoRefreshIntervals; another value does nothing.
  void SetAutoRefresh(std::chrono::seconds interval);
  // Ascending by `column`; again on the same column, descending, and back.
  void SortBy(services::ModuleColumn column);
  // View input: whether the tab shows. Auto-refresh runs only while it does.
  void SetVisible(bool visible);

  [[nodiscard]] const ModulesState& state() const noexcept { return published_; }

  // What the enablement rules (modules_controller.cpp) read.
  struct EnablementInputs {
    bool stopped = false;
    bool searching = false;
    bool pattern_valid = true;
    bool searched = false;  // A search completed: Refresh has a query.
    bool verify = false;
  };

 private:
  void StartSearch(const services::ModuleQuery& query, services::Busy busy);
  // `query` with its check under the options of the moment, or as one nobody asked for
  // (modules_checks.cpp, as the next one).
  [[nodiscard]] services::ModuleQuery WithCheck(services::ModuleQuery query,
                                                services::Busy busy) const;
  // Drops the results of Verify Signature a completed search replaces: all of them after a search
  // with a check the user asked for, else those of rows gone or with another file. Reads only the
  // rows with a result.
  void KeepChecked(const services::ModuleQuery& query);
  void OnDone(std::uint64_t generation, Result<services::ModuleSearchResult> result);
  // The order changed during the search: its rows are sorted again on a worker, as the end of the
  // search, so they show with their order in one step.
  void SortArrived(services::ModuleSearchResult result);
  // Sorts the rows shown by order_ on a worker.
  void RequestSort();
  void OnSorted(std::uint64_t generation, const Result<std::vector<std::uint32_t>>& result);
  // Starts the Auto-refresh timer while an interval is set and the tab shows; stops it otherwise.
  void RestartTimer();
  // Auto-refresh: the rows' query again, unless a search runs or none completed.
  void RefreshInBackground();
  void CheckPattern();
  [[nodiscard]] bool Enabled(ModuleCommand command) const;
  [[nodiscard]] EnablementInputs CurrentInputs() const;
  void Publish();

  services::ModuleService& service_;
  ModulesView& view_;
  SignaturesController* signatures_;
  services::ModuleQuery query_;
  // The query's check is query_.check; this is what it was last, kept while Verify is off.
  bool unverified_only_ = false;
  std::optional<services::SignatureOptions> signature_options_;  // None for qi modules.
  services::ModuleCheckProgress checks_;
  // Verify Signature's results by row, with the file of each; none for qi modules. Their files'
  // identities are read again after each search (FileFactsTracker::Recheck).
  std::optional<FileFactsTracker> checked_;
  bool nt_paths_ = false;
  std::optional<query::RegexError> pattern_error_;
  SearchState search_ = SearchState::kIdle;
  std::uint64_t search_number_ = 0;
  std::shared_ptr<const std::vector<services::FoundModule>> rows_;
  std::vector<std::uint32_t> by_base_;  // services::IndexByBase of rows_.
  std::size_t found_ = 0;
  std::size_t processes_ = 0;
  std::vector<services::ModuleFailure> failures_;
  services::SystemViewsNote system_views_;
  std::wstring failure_;
  std::optional<std::chrono::system_clock::time_point> taken_;
  services::ModuleQuery searching_;  // The query in flight.
  services::ModuleQuery searched_;   // The query of the rows shown.
  bool background_ = false;          // The search in flight is continuous.
  // The order the search in flight sorts its rows by.
  std::optional<services::ModuleOrder> searching_order_;
  std::chrono::seconds auto_refresh_{0};
  bool visible_ = false;
  std::optional<services::ModuleOrder> order_;
  services::Ticket ticket_;  // The search in flight, or the sort that ends it.
  services::Ticket sort_;
  services::Ticket timer_;
  ModulesState published_;
};

}  // namespace qi::controllers
