#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/controllers/controller_base.h"
#include "qi/query/regex_error.h"
#include "qi/services/handle_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {

// Every command of the Handles tab and qi handles, in its enablement table
// (handles_controller.cpp).
enum class HandleCommand : std::uint8_t {
  kSearch,
  kCancel,
  kPattern,        // The Find box.
  kRegex,          // The .* toggle.
  kType,           // The Type list.
  kUnnamed,        // The Unnamed check box.
  kNtPaths,        // View > Show NT Paths.
  kProcess,        // The process a search lists (qi handles -p).
  kRefresh,        // Refresh: the rows' query again.
  kAutoRefresh,    // The Auto-refresh interval.
  kSort,           // A column header click.
  kCopyName,       // The Handle context menu's Copy Name.
  kFindInModules,  // The Modules button: the pattern searched on the Modules tab.
};
inline constexpr std::size_t kHandleCommandCount = 13;

// The Auto-refresh choices; 0 is off, the default.
inline constexpr std::array<std::chrono::seconds, 5> kAutoRefreshIntervals{
    std::chrono::seconds{0}, std::chrono::seconds{5}, std::chrono::seconds{10},
    std::chrono::seconds{30}, std::chrono::seconds{60}};

using HandleEnablement = Enablement<HandleCommand, kHandleCommandCount>;

enum class SearchState : std::uint8_t {
  kIdle,       // No search yet.
  kSearching,  // Rows arrive.
  kDone,
  kCanceled,  // Cancel, or a search started over it; the rows found so far stay.
  kFailed,    // `failure` says why.
};

// The Handles tab's model state, which the view renders.
struct HandlesState {
  services::HandleQuery query;
  bool nt_paths = false;  // Rows show their NT name instead of the drive form.
  std::optional<query::RegexError> pattern_error;  // The pattern as a regular expression.
  SearchState search = SearchState::kIdle;
  std::uint64_t search_number = 0;  // Of the last search started, for Stop in the task list.
  std::size_t done = 0;             // Handles named so far.
  std::size_t total = 0;            // Handles to name.
  std::size_t found = 0;            // Rows.
  std::size_t pending_io = 0;
  std::size_t background_count = 0;  // An Auto-refresh search or its sort in flight.
  std::wstring failure;
  std::optional<std::chrono::system_clock::time_point> taken;  // The snapshot of the rows.
  std::vector<std::wstring> types;                             // For the Type list.
  std::chrono::seconds auto_refresh{0};                        // One of kAutoRefreshIntervals.
  std::optional<services::HandleOrder> order;                  // None: the order found.
  std::size_t busy_count = 0;
  HandleEnablement enablement;

  friend bool operator==(const HandlesState&, const HandlesState&) = default;
};

// The Handles tab as its controller drives it, and qi handles' console output. Called on the
// controller thread only.
class HandlesView {
 public:
  HandlesView() = default;
  HandlesView(const HandlesView&) = delete;
  HandlesView& operator=(const HandlesView&) = delete;
  HandlesView(HandlesView&&) = delete;
  HandlesView& operator=(HandlesView&&) = delete;
  virtual ~HandlesView() = default;

  // The rows to show, in the order found: shared, and read only on the controller thread. While a
  // search runs, the controller appends to the same vector and calls again; a call with another
  // vector replaces the rows and their order: `order` as ShowOrder's, or empty for the order found.
  virtual void ShowRows(const std::shared_ptr<const std::vector<services::FoundHandle>>& rows,
                        const std::vector<std::uint32_t>& order) = 0;
  // The rows in the state's order: the index of each row shown, in display order. Rows appended
  // later follow it in the order found.
  virtual void ShowOrder(const std::vector<std::uint32_t>& order) = 0;
  // Called when any field of the state changes.
  virtual void ShowState(const HandlesState& state) = 0;
};

// The Handles tab's controller: holds the query, validates the pattern as it changes
// (HandleService::CheckPattern), runs one search at a time and appends its batches to the rows.
// A search started while one runs cancels it, and the older search's batches and result are
// dropped. Search and Refresh are busy and show rows as they arrive. Auto-refresh runs the rows'
// query again every interval while the tab is visible and no search runs, and when the tab shows
// again; it is continuous, and its rows replace those shown once it completes. A sort runs on a
// worker after the search, and again when the rows change. A replaced result is dropped through
// HandleService::Discard. Confined to the controller thread; the service and `view` outlive it.
class HandlesController final : public ControllerBase {
 public:
  HandlesController(services::HandleService& service, HandlesView& view);
  HandlesController(const HandlesController&) = delete;
  HandlesController& operator=(const HandlesController&) = delete;
  HandlesController(HandlesController&&) = delete;
  HandlesController& operator=(HandlesController&&) = delete;
  ~HandlesController();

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
  // An empty type lists every type.
  void SetType(std::wstring type);
  void SetUnnamed(bool unnamed);
  void SetNtPaths(bool nt_paths);
  // One process by PID, or by a prefix of its name; neither lists every process.
  void SetProcess(std::optional<std::uint32_t> pid, std::wstring name);
  // The query of the rows shown, again.
  void Refresh();
  // One of kAutoRefreshIntervals; another value does nothing.
  void SetAutoRefresh(std::chrono::seconds interval);
  // Ascending by `column`; again on the same column, descending, and back.
  void SortBy(services::HandleColumn column);
  // View input: whether the tab shows. Auto-refresh runs only while it does.
  void SetVisible(bool visible);

  [[nodiscard]] const HandlesState& state() const noexcept { return published_; }
  // Every row of the last search, in the order found.
  [[nodiscard]] const std::vector<services::FoundHandle>& rows() const noexcept { return *rows_; }

  // What the enablement rules (handles_controller.cpp) read.
  struct EnablementInputs {
    bool stopped = false;
    bool searching = false;
    bool pattern_valid = true;
    bool searched = false;  // A search has started: Refresh has a query.
    std::size_t busy = 0;
  };

 private:
  // Runs `query`: busy rows appear as they arrive; continuous rows replace the shown ones at the
  // end.
  void StartSearch(const services::HandleQuery& query, services::Busy busy);
  void OnBatch(std::uint64_t generation, const services::HandleBatch& batch);
  void OnDone(std::uint64_t generation, Result<services::HandleSearchResult> result);
  void RequestSort(services::Busy busy);
  void OnSorted(std::uint64_t generation, Result<std::vector<std::uint32_t>> result);
  // Starts the Auto-refresh timer while an interval is set and the tab shows; stops it otherwise.
  void RestartTimer();
  void OnTick(std::uint64_t generation);
  // Shows `rows` in place of the rows shown, which go to HandleService::Discard.
  void ReplaceRows(std::shared_ptr<std::vector<services::FoundHandle>> rows,
                   const std::vector<std::uint32_t>& order = {});
  void CheckPattern();
  [[nodiscard]] bool Enabled(HandleCommand command) const;
  [[nodiscard]] EnablementInputs CurrentInputs() const;
  void Publish();

  services::HandleService& service_;
  HandlesView& view_;
  services::HandleQuery query_;
  bool nt_paths_ = false;
  std::optional<query::RegexError> pattern_error_;
  SearchState search_ = SearchState::kIdle;
  std::uint64_t search_number_ = 0;
  std::size_t done_ = 0;
  std::size_t total_ = 0;
  std::size_t pending_io_ = 0;
  std::wstring failure_;
  std::optional<std::chrono::system_clock::time_point> taken_;
  std::vector<std::wstring> types_;
  // Never changed while a sort reads it: a search makes a new vector.
  std::shared_ptr<std::vector<services::FoundHandle>> rows_ =
      std::make_shared<std::vector<services::FoundHandle>>();
  // The continuous search's rows, shown when it completes.
  std::shared_ptr<std::vector<services::FoundHandle>> pending_;
  // A completed continuous search's rows, shown when their sort arrives.
  std::shared_ptr<std::vector<services::FoundHandle>> sorting_;
  services::HandleQuery searched_;  // The query of the rows shown or arriving.
  bool searched_once_ = false;
  bool background_ = false;  // The search in flight is continuous.
  std::chrono::seconds auto_refresh_{0};
  bool visible_ = false;
  std::optional<services::HandleOrder> order_;
  services::Ticket ticket_;  // The search in flight.
  services::Ticket sort_;
  services::Ticket timer_;
  HandlesState published_;
};

}  // namespace qi::controllers
