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
#include "qi/controllers/counter_tracker.h"
#include "qi/controllers/dotnet_tracker.h"
#include "qi/controllers/file_facts_tracker.h"
#include "qi/controllers/notice.h"
#include "qi/controllers/signatures_controller.h"
#include "qi/history/published.h"
#include "qi/services/busy.h"
#include "qi/services/checked_file.h"
#include "qi/services/disk_counters_service.h"
#include "qi/services/dotnet_service.h"
#include "qi/services/file_facts_service.h"
#include "qi/services/network_counters_service.h"
#include "qi/services/operation.h"
#include "qi/services/process_service.h"
#include "qi/services/settings_service.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/file_facts_map.h"
#include "qi/snapshot/highlight.h"
#include "qi/snapshot/process_activity.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::controllers {

enum class UpdateMode : std::uint8_t { kLive, kPaused };

// Every command of the Processes tab, in its enablement table (processes_controller.cpp).
enum class ProcessCommand : std::uint8_t {
  kRefreshNow,    // View > Refresh Now (F5).
  kPauseUpdates,  // View > Pause Updates (Space).
  kProcessTree,   // View > Process Tree (Ctrl+T).
  kSort,          // A column header click.
  kCancel,        // Stops a Refresh Now in flight.
  kFilter,        // The filter box.
  kPseudoRows,    // View > Show Pseudo Rows.
  kHeatmap,       // View > Heatmap Shading.
  kHighlights,    // View > Highlight Colors.
  kColumns,       // View > Columns, a header drag or a width change.
  kColumnSets,    // View > Column Sets: save, load, rename and delete.
  kInterval,      // View > Update Interval.
  kLowerPane,     // View > Show Lower Pane, View > Lower Pane, Show Handles, Show Modules.
};
inline constexpr std::size_t kProcessCommandCount = 13;

using ProcessEnablement = Enablement<ProcessCommand, kProcessCommandCount>;

// A system counter of the pair the list shows, as a percent.
struct SystemFigure {
  std::optional<double> percent;  // nullopt until known, or when the read failed.
  std::wstring error;             // Why the read failed.

  friend bool operator==(const SystemFigure&, const SystemFigure&) = default;
};

// A system counter of the pair the list shows, as bytes per second.
struct SystemRate {
  std::optional<std::uint64_t> bytes_per_second;  // nullopt until known, or when the read failed.
  std::wstring error;                             // Why the read failed.

  friend bool operator==(const SystemRate&, const SystemRate&) = default;
};

// The Processes tab's model state, which the view renders: the saved choices, and what is not
// saved.
struct ProcessesState : services::ProcessesViewChoice {
  std::wstring filter;
  std::optional<ProcessKey> selection;  // Cleared when its process leaves the snapshot.
  std::uint64_t snapshot = 0;  // The number (history::Latest::ticks) of the pair the list shows.
  // The selection's handle count in that pair; nullopt when unknown.
  std::optional<std::uint32_t> selected_handles;
  std::optional<std::uint64_t> selected_virtual_size;  // Likewise.
  UpdateMode updates = UpdateMode::kLive;
  SystemFigure cpu;            // Busy time of every processor.
  SystemFigure commit;         // Committed memory of the commit limit.
  SystemFigure memory;         // Physical memory in use of the physical memory Windows has.
  SystemFigure disk;           // The physical disks' mean active time.
  SystemRate network;          // Sent plus received by the hardware network adapters.
  CounterState traffic;        // The network counters session, for the Network column.
  CounterState disk_counters;  // The disk counters session, for the Disk column.
  // Whether the rows shown carry rates of the session `traffic` or `disk_counters` tells of
  // (paused, of the table kept). False, the column's cells are blank while the status is kCounting.
  bool traffic_in_rows = false;
  bool disk_in_rows = false;
  // What was checked of the rows' files, for the file columns and the packed highlight: never null.
  std::shared_ptr<const snapshot::FileFactsMap> files =
      std::make_shared<const snapshot::FileFactsMap>();
  std::size_t files_left = 0;  // Rows whose file is still being read or checked.
  // Rows whose signature check Stop ended, in order.
  std::vector<snapshot::FileRowKey> files_stopped;
  bool checks_signatures = false;  // Some of them wait for a signature.
  bool verify_signatures = false;  // Options > Verify Signatures.
  std::size_t busy_count = 0;
  ProcessEnablement enablement;

  friend bool operator==(const ProcessesState&, const ProcessesState&) = default;
};

// The Processes tab as its controller drives it. Called on the controller thread only.
class ProcessesView {
 public:
  ProcessesView() = default;
  ProcessesView(const ProcessesView&) = delete;
  ProcessesView& operator=(const ProcessesView&) = delete;
  ProcessesView(ProcessesView&&) = delete;
  ProcessesView& operator=(ProcessesView&&) = delete;
  virtual ~ProcessesView() = default;

  // The rows to show: immutable, shared.
  virtual void ShowRows(const std::shared_ptr<const snapshot::ArrangedRows>& rows) = 0;
  // Called when any field of the state changes.
  virtual void ShowState(const ProcessesState& state) = 0;
};

// The file of `process`: its image, whose path the check reads again (services::CheckedFile).
// Empty when the snapshot did not read the image path.
[[nodiscard]] services::CheckedFile FileOf(const snapshot::ProcessRow& process);

// A column set's new name.
struct ColumnSetRename {
  std::wstring from;
  std::wstring to;
};

// The Processes tab's controller: has each ambient snapshot pair arranged (ordered and filtered,
// ProcessService::Arrange) while updates are live and the tab is visible, and shows the result.
// It holds the filter, the selection (by ProcessKey), the update mode and the saved choices
// (services::ProcessesViewChoice: the order, the pseudo rows, the columns and their sets, the
// highlights, the heatmap and the update interval), runs Refresh Now, and computes the enablement
// table. It tells the service which columns the snapshots read: those the shown columns and the
// highlights need, the user, which the filter matches, and the image path, which the filter
// matches and the icons load from. Ambient updates never count as
// busy; Refresh Now and an arrangement after a user change do.
//
// While the .NET highlight is on, the processes on screen are checked for .NET in the background
// (DotNetTracker); a changed result arranges the pair shown again, continuous.
//
// The files of the processes on screen are read in the background (FileFactsTracker) for the file
// columns that show and the packed highlight, and their signatures checked for Verified Signer once
// Verify Signatures is on. A sort by a file column needs every process's. Its rows are placed by
// the answers there when the user sorts, and placed again once every answer asked for is in: not at
// each answer, and a row without one is last meanwhile.
//
// The Network and Disk columns' counts come from the counters sessions (a CounterTracker each, as
// CounterSubscriber::kProcessList), which the list counts with while the tab shows, the window is
// not minimized and the session's column shows. An arrangement sorts and shades by the counts shown
// when it starts, and its rows carry them (ArrangedRows::traffic and ArrangedRows::disk).
//
// One arrangement runs at a time. A later request waits for it and takes the newest state when it
// starts; a user change also cancels the one in flight, whose result is dropped.
//
// A process that joined or left since the rows shown before is marked new or exiting until the next
// pair shows. Showing a hidden tab marks none.
//
// Confined to the controller thread; the services, `notices` and `view` outlive it.
class ProcessesController final : public ControllerBase {
 public:
  // `names` are the pseudo rows' shown names, which the filter and the name sort read; `own_sid`
  // is this program's user, for the own highlight, empty when it could not be read. The choices
  // start as `settings` holds them, and each change is saved; the filter is not.
  ProcessesController(services::ProcessService& service, services::DotNetService& dot_net,
                      services::FileFactsService& files, services::NetworkCountersService& counters,
                      services::DiskCountersService& disk_counters,
                      services::SettingsService& settings, SignaturesController& signatures,
                      Notices& notices, ProcessesView& view, snapshot::PseudoRowNames names,
                      std::wstring own_sid);
  ProcessesController(const ProcessesController&) = delete;
  ProcessesController& operator=(const ProcessesController&) = delete;
  ProcessesController(ProcessesController&&) = delete;
  ProcessesController& operator=(ProcessesController&&) = delete;
  ~ProcessesController();

  // Watches the ambient refresh and shows the initial state.
  void Start();
  // Shutdown step 1: every command disabled, the operations canceled, and no result applied from
  // here on. Idempotent. Stop publishes last: state() and the view keep the busy count it
  // published, although a canceled operation's guard still lowers busy_count().
  void Stop();

  // Commands; each does nothing while its enablement is off.
  void RefreshNow();
  void TogglePause();
  void ShowTree();
  // kName cycles ascending, descending, tree; another column sorts flat ascending, then toggles.
  void SortBy(snapshot::ProcessColumn column);
  void SetFilter(std::wstring filter);
  void TogglePseudoRows();
  void ToggleHeatmap();
  void SetHighlights(const snapshot::HighlightPalette& highlights);
  // Shows `columns`. The tree returns when the column the list is sorted by is not among them.
  void SetColumns(const snapshot::ColumnLayout& columns);
  // `name` is cleaned (snapshot::CleanSetName); an empty one, or an unknown one to load, rename or
  // delete, does nothing. A save or a rename that is refused changes nothing and returns why.
  snapshot::ColumnSetRefusal SaveColumnSet(const std::wstring& name);
  void LoadColumnSet(const std::wstring& name);
  snapshot::ColumnSetRefusal RenameColumnSet(const ColumnSetRename& rename);
  void DeleteColumnSet(const std::wstring& name);
  // One of services::kUpdateIntervals.
  void SetInterval(std::chrono::milliseconds interval);
  // View > Show Lower Pane.
  void ToggleLowerPane();
  // Shows the lower pane with `view`: View > Lower Pane, and the Process menu's Show Handles and
  // Show Modules.
  void ShowLowerPane(services::LowerView view);
  void Cancel();

  // Verify Signature of the file of `process`, a row shown, also an exiting one, through
  // SignaturesController; the result shows in the Verified Signer column, whatever the options.
  // Nothing for a process without a file.
  void VerifySignature(const snapshot::ProcessRow& process);
  // Stop in the task list: the file reads and signature checks asked for now.
  void StopFiles();
  // The signature options, from SignaturesController: first those the program starts with. Turning
  // Verify Signatures on later shows Verified Signer, a choice saved as the user's.
  void SetSignatures(const services::SignatureOptions& options);

  // View input: the processes on screen, whose files are read (FileFactsTracker) and which are
  // checked for .NET (DotNetTracker) while the columns and highlights need it and the tab shows.
  void ShowOnScreen(std::vector<ProcessKey> processes);
  // View input: the selected row, or none.
  void Select(std::optional<ProcessKey> key);
  // View input: whether the tab shows. Hidden, nothing is arranged and the list does not count;
  // showing it arranges the newest pair when a request was held back.
  void SetVisible(bool visible);
  // View input: whether the window is minimized, when no file is read and the list does not count.
  void SetMinimized(bool minimized);

  [[nodiscard]] const ProcessesState& state() const noexcept { return published_; }

  // What the enablement rules (processes_controller.cpp) read.
  struct EnablementInputs {
    bool stopped = false;
    bool refreshing = false;  // A Refresh Now in flight.
    std::size_t busy = 0;
  };

 private:
  void OnAmbient(std::uint64_t generation, const history::Latest& latest);
  void OnRefreshed(std::uint64_t generation, Result<history::Latest> result);
  // Keeps `latest` as the newest pair; live or with `force`, makes it the pair the list shows and
  // requests its arrangement.
  void Offer(const history::Latest& latest, bool force);
  // Saves `next` and takes it: new snapshot columns go to the service, and a change the rows
  // depend on requests a busy arrangement.
  void Choose(services::ProcessesViewChoice next);
  // `choice` with the tree in place of a sort by a column that does not show.
  [[nodiscard]] static services::ProcessesViewChoice Normalized(
      services::ProcessesViewChoice choice);
  // The .NET checks run while their highlight is on and the tab shows.
  void FollowDotNet();
  // The file checks (processes_files.cpp).
  // Asks for what the columns and highlights need of the rows on screen, or of every row for a sort
  // by a file column.
  void FollowFiles();
  void OnFiles(bool packed_changed);
  // Whether the list is sorted by a column of the files.
  [[nodiscard]] bool SortsByFile() const;
  // The facts a sort places the rows by; new ones only once every answer is in, or for a sort the
  // user chose.
  [[nodiscard]] const std::shared_ptr<const snapshot::FileFactsMap>& SortFiles();
  // Says that a sort the user chose reads every process's file, while some are left.
  void NotifySortReads();
  // The list counts with each session while the tab shows, the window is not minimized and the
  // session's column shows (processes_counters.cpp). The caller publishes.
  void FollowCounters();
  // The traffic shown; null as CounterTracker::table is.
  [[nodiscard]] std::shared_ptr<const snapshot::ProcessTraffic> TrafficShown() const;
  // A tracker's change: ArrangeNewRates, then publishes.
  void OnCounters();
  // The session of each tracker's table with known rates; 0 without one.
  struct RatedSessions {
    std::uint64_t traffic = 0;
    std::uint64_t disk = 0;
  };
  [[nodiscard]] RatedSessions RatesShown() const;
  // Arranges when a tracker shows rates of a session the last arrangement had none of, since the
  // rows carry the counts of their arrangement.
  void ArrangeNewRates();
  // The columns the snapshots read for `choice`.
  [[nodiscard]] static snapshot::ColumnSet Requested(const services::ProcessesViewChoice& choice);
  // Arranges pair_ with the current choices: now, after the arrangement in flight, or when the tab
  // shows again. Busy for a user change, which supersedes the one in flight.
  void RequestArrangement(services::Busy busy);
  void StartArrangement(services::BusyGuard busy);
  void OnArranged(std::uint64_t generation,
                  Result<std::shared_ptr<const snapshot::ArrangedRows>> result);
  // The enablement rule of `command` on the current counts, which a guard can lower between two
  // publications.
  [[nodiscard]] bool Enabled(ProcessCommand command) const;
  [[nodiscard]] EnablementInputs CurrentInputs() const;
  // Computes the state and sends it to the view when it changed.
  void Publish();

  services::ProcessService& service_;
  services::SettingsService& settings_;
  Notices& notices_;
  ProcessesView& view_;
  snapshot::PseudoRowNames names_;
  bool started_ = false;
  std::wstring own_sid_;
  services::ProcessesViewChoice choice_;
  std::wstring filter_;
  std::optional<ProcessKey> selection_;
  UpdateMode updates_ = UpdateMode::kLive;
  DotNetTracker dot_net_;
  SignaturesController& signatures_;
  FileFactsTracker files_;
  services::SignatureOptions signature_options_;
  bool signatures_followed_ = false;  // SetSignatures was called.
  std::vector<ProcessKey> on_screen_;
  std::shared_ptr<const snapshot::FileFactsMap> sort_files_;  // SortFiles' last.
  bool sort_chosen_ = false;  // The user sorted since the last arrangement began.
  bool minimized_ = false;
  history::Latest newest_;  // The newest pair received.
  history::Latest pair_;    // The pair the list shows or is about to; frozen while paused.
  // The snapshot of the rows shown, and the one they were marked new and exiting against.
  std::shared_ptr<const snapshot::ProcessSnapshot> shown_;
  std::shared_ptr<const snapshot::ProcessSnapshot> marked_against_;
  services::Ticket refresh_;  // The Refresh Now in flight.
  bool visible_ = true;
  bool stale_ = false;                      // A request held back while hidden.
  std::optional<std::uint64_t> arranging_;  // The generation of the arrangement in flight.
  services::Ticket arrange_;
  bool queued_ = false;              // Another starts when it ends.
  services::BusyGuard queued_busy_;  // Held for a queued user change.
  ProcessesState published_;
  RatedSessions arranged_rates_;  // RatesShown() when the last arrangement started,
  RatedSessions rows_rates_;      // and when that of the rows shown did.
  bool toggling_ = false;         // TogglePause arranges once for both trackers.
  // Last: their callback reaches the members above and both trackers, so the constructor starts
  // neither.
  NetworkCounterTracker traffic_;
  DiskCounterTracker disk_;
};

}  // namespace qi::controllers
