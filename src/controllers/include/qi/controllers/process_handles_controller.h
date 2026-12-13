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
#include "qi/services/handle_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {

// Every command of the lower pane's Handles view, in its enablement table
// (process_handles_controller.cpp).
enum class ProcessHandleCommand : std::uint8_t {
  kCopyName,  // The Handle context menu's Copy Name.
};
inline constexpr std::size_t kProcessHandleCommandCount = 1;

using ProcessHandleEnablement = Enablement<ProcessHandleCommand, kProcessHandleCommandCount>;

// The lower pane's model state, which the view renders.
struct ProcessHandlesState {
  std::optional<ProcessKey> process;  // The process the rows are of, or are about to be.
  bool nt_paths = false;              // Rows show their NT name instead of the drive form.
  SearchState search = SearchState::kIdle;
  std::size_t found = 0;  // Rows shown.
  std::wstring failure;
  std::optional<std::chrono::system_clock::time_point> taken;  // The snapshot of the rows.
  std::size_t background_count = 0;
  ProcessHandleEnablement enablement;

  friend bool operator==(const ProcessHandlesState&, const ProcessHandlesState&) = default;
};

// The lower pane's Handles view as its controller drives it. Called on the controller thread only.
class ProcessHandlesView {
 public:
  ProcessHandlesView() = default;
  ProcessHandlesView(const ProcessHandlesView&) = delete;
  ProcessHandlesView& operator=(const ProcessHandlesView&) = delete;
  ProcessHandlesView(ProcessHandlesView&&) = delete;
  ProcessHandlesView& operator=(ProcessHandlesView&&) = delete;
  virtual ~ProcessHandlesView() = default;

  // The rows to show, in the order found: immutable, shared. Empty for no process.
  virtual void ShowRows(const std::shared_ptr<const std::vector<services::FoundHandle>>& rows) = 0;
  // Called when any field of the state changes.
  virtual void ShowState(const ProcessHandlesState& state) = 0;
};

// The lower pane's controller: the handles of the selected process, every one with its name or the
// reason it has none, through HandleService::Search. View-bound and continuous: while the pane is
// visible, a query runs when the selection changes, and when the process's handle count in a later
// snapshot differs from the one at the last query, once the rest after that query has passed. The
// rest lasts as many snapshots as arrived during the query, plus one, so it is at least as long as
// the query took and the pane's name calls, which share the qi-names worker with a Handles tab
// search, run at most half the time. One query runs at a time; a change during it waits, and a
// change of process cancels it. Hidden, nothing starts; shown again, the pane queries under the
// same rules. The rows of a query replace the shown ones when it completes; a row of another
// process with the same PID (a reuse) is left out. Confined to the controller thread; the service
// and `view` outlive it.
class ProcessHandlesController final : public ControllerBase {
 public:
  ProcessHandlesController(services::HandleService& service, ProcessHandlesView& view);
  ProcessHandlesController(const ProcessHandlesController&) = delete;
  ProcessHandlesController& operator=(const ProcessHandlesController&) = delete;
  ProcessHandlesController(ProcessHandlesController&&) = delete;
  ProcessHandlesController& operator=(ProcessHandlesController&&) = delete;
  ~ProcessHandlesController();

  // Shows the initial state.
  void Start();
  // Shutdown step 1: every command disabled, the query canceled, and no result applied from here
  // on. Idempotent. Publishes last.
  void Stop();

  // View input: the selected process, the number of the process snapshot the list shows
  // (ProcessesState::snapshot) and the process's handle count in it (selected_handles).
  void Follow(std::optional<ProcessKey> process, std::uint64_t snapshot,
              std::optional<std::uint32_t> handle_count);
  // View input: whether the pane shows (the Processes tab selected and the pane on).
  void SetVisible(bool visible);
  void SetNtPaths(bool nt_paths);

  [[nodiscard]] const ProcessHandlesState& state() const noexcept { return published_; }
  [[nodiscard]] const std::shared_ptr<const std::vector<services::FoundHandle>>& rows()
      const noexcept {
    return rows_;
  }

 private:
  struct Target {
    std::optional<ProcessKey> process;
    std::uint64_t snapshot = 0;
    std::optional<std::uint32_t> handle_count;

    friend bool operator==(const Target&, const Target&) = default;
  };

  // Starts a query for `wanted_` when the pane shows, none runs, and the rows are of another
  // process, or of another handle count with the rest passed.
  void Update();
  void StartQuery(const ProcessKey& process);
  void OnBatch(std::uint64_t generation, const services::HandleBatch& batch);
  void OnDone(std::uint64_t generation, Result<services::HandleSearchResult> result);
  void ShowNoRows();
  void Publish();

  services::HandleService& service_;
  ProcessHandlesView& view_;
  Target wanted_;
  std::optional<Target> queried_;  // Of the rows shown or arriving.
  std::uint64_t rest_until_ = 0;   // A query of the same process starts after this snapshot.
  bool visible_ = false;
  bool nt_paths_ = false;
  bool querying_ = false;
  std::shared_ptr<std::vector<services::FoundHandle>> arriving_;
  std::shared_ptr<const std::vector<services::FoundHandle>> rows_ =
      std::make_shared<const std::vector<services::FoundHandle>>();
  SearchState search_ = SearchState::kIdle;
  std::wstring failure_;
  std::optional<std::chrono::system_clock::time_point> taken_;
  services::Ticket ticket_;
  ProcessHandlesState published_;
};

}  // namespace qi::controllers
