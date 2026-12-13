#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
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
  kPattern,  // The Find box.
  kRegex,    // The .* toggle.
  kType,     // The Type list.
  kUnnamed,  // The Unnamed check box.
  kNtPaths,  // View > Show NT Paths.
  kProcess,  // The process a search lists (qi handles -p).
};
inline constexpr std::size_t kHandleCommandCount = 8;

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
  std::size_t done = 0;   // Handles named so far.
  std::size_t total = 0;  // Handles to name.
  std::size_t found = 0;  // Rows.
  std::size_t pending_io = 0;
  std::wstring failure;
  std::optional<std::chrono::system_clock::time_point> taken;  // The snapshot of the rows.
  std::vector<std::wstring> types;                             // For the Type list.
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

  // A search starts: the rows shown go.
  virtual void ClearRows() = 0;
  // Rows a search found, after those already shown.
  virtual void AppendRows(const std::vector<services::FoundHandle>& rows) = 0;
  // Called when any field of the state changes.
  virtual void ShowState(const HandlesState& state) = 0;
};

// The Handles tab's controller: holds the query, validates the pattern as it changes
// (HandleService::CheckPattern), runs one search at a time and appends its batches to the rows.
// A search started while one runs cancels it, and the older search's batches and result are
// dropped. Search is busy. Confined to the controller thread; the service and `view` outlive it.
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

  [[nodiscard]] const HandlesState& state() const noexcept { return published_; }
  // Every row of the last search, in the order found.
  [[nodiscard]] const std::vector<services::FoundHandle>& rows() const noexcept { return rows_; }

  // What the enablement rules (handles_controller.cpp) read.
  struct EnablementInputs {
    bool stopped = false;
    bool searching = false;
    bool pattern_valid = true;
    std::size_t busy = 0;
  };

 private:
  void OnBatch(std::uint64_t generation, const services::HandleBatch& batch);
  void OnDone(std::uint64_t generation, Result<services::HandleSearchResult> result);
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
  std::size_t done_ = 0;
  std::size_t total_ = 0;
  std::size_t pending_io_ = 0;
  std::wstring failure_;
  std::optional<std::chrono::system_clock::time_point> taken_;
  std::vector<std::wstring> types_;
  std::vector<services::FoundHandle> rows_;
  services::Ticket ticket_;  // The search in flight.
  HandlesState published_;
};

}  // namespace qi::controllers
