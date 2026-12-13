#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qi/controllers/about_controller.h"
#include "qi/controllers/handles_controller.h"
#include "qi/controllers/log_controller.h"
#include "qi/controllers/process_handles_controller.h"
#include "qi/controllers/processes_controller.h"
#include "qi/controllers/shell_controller.h"
#include "qi/snapshot/column_layout.h"
#include "qi/ui/about_dialog.h"
#include "qi/ui/busy_cursor.h"
#include "qi/ui/color_chooser.h"
#include "qi/ui/dialog.h"
#include "qi/ui/elevation_banner.h"
#include "qi/ui/handles_page.h"
#include "qi/ui/icons.h"
#include "qi/ui/lower_pane.h"
#include "qi/ui/metrics.h"
#include "qi/ui/modal_shells.h"
#include "qi/ui/processes_dialogs.h"
#include "qi/ui/processes_page.h"
#include "qi/ui/text_window.h"
#include "qi/ui/theme.h"
#include "qi/ui/win32_dispatcher.h"
#include "qi/ui/window.h"
#include "qi/workers/operation.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::ui {

// The command ids of the menu bar, the toolbar, the accelerators and the status row.
enum class CommandId : WORD {
  kExit = 40001,
  kThemeLight,
  kThemeDark,
  kThemeSystem,
  kShowLog,
  kDebugLogFile,
  kOpenLogFolder,
  kSaveDiagnostics,
  kAbout,
  kOpenCapture,  // The toolbar's fixed set, in legend order.
  kSaveCapture,
  kCapture,
  kAutoscroll,
  kPauseUpdates,
  kClear,
  kFilter,
  kHighlight,
  kFindHandle,
  kUnlock,
  kProperties,
  kKill,
  kRefreshNow,
  kProcessTree,
  kShowPseudoRows,
  kTab1,  // Ctrl+1 to Ctrl+5: Processes to Network.
  kTab2,
  kTab3,
  kTab4,
  kTab5,
  kNewWarnings,  // The status row's marker.
  kRestartAsAdministrator,
  kColumns,
  kSaveColumnSet,
  kOrganizeColumnSets,
  kHighlightColors,
  kHeatmap,
  kInterval1,  // View > Update Interval, in services::kUpdateIntervals' order.
  kInterval2,
  kInterval3,
  kInterval4,
  kInterval5,
  kShowLowerPane,       // View > Show Lower Pane (Ctrl+L).
  kLowerHandles,        // View > Lower Pane > Handles (Ctrl+H).
  kLowerModules,        // Disabled until the module list exists.
  kLowerThreads,        // Disabled until the thread list exists.
  kShowNtPaths,         // View > Show NT Paths.
  kColumnSet1 = 41000,  // View > Column Sets: the saved sets, at most snapshot::kMostColumnSets.
};
inline constexpr std::size_t kToolCount = 12;
inline constexpr std::size_t kTabCount = 5;
inline constexpr int kProcessesTab = 0;  // Tab indexes.
inline constexpr int kHandlesTab = 2;
// Pixels around a toolbar icon at 96 DPI: a button is as high as the icon side plus this, scaled.
inline constexpr int kToolPadding = 6;
// A notice stays this long unless a later one replaces it.
inline constexpr std::chrono::milliseconds kNoticeShown{8000};

// What the main window draws with and reports to; each outlives it.
struct MainWindowContext {
  DialogContext dialogs;
  workers::Workers* workers = nullptr;  // Builds the icon cache for a DPI (RequestIcons).
  ColorChooser* colors = nullptr;       // Highlight Colors' Change Color.
  std::wstring common_controls;         // About's Common Controls line.
  snapshot::ColumnLayout columns{};     // The process list's, from the settings.
  // The UI icons the start-up worker loaded (LoadStartIcons). Of another side, the window uses
  // them until its own arrive (RequestIcons); missing, it loads its own on the UI thread.
  std::unique_ptr<IconCache> start_icons;
  WindowIcons start_window_icons{};  // Of another DPI, the window loads its own.
  // WM_ENDSESSION: runs the ordered shutdown and returns when it has finished.
  std::function<void(workers::Trigger)> end_session;
};

// The main window: the menu bar (drawn dark through chrome_paint), the toolbar (icon-only, a
// tooltip with the shortcut and an accessible name per button), the tab strip over five pages (the
// first a ProcessesPage with its LowerPane, the third a HandlesPage) with the banner of an
// unelevated run between, and the status row (CPU and Commit, notice, Paused, background-task
// count, new-warnings marker). It renders the shell, processes, handles, lower pane, log and About
// controllers' state and forwards every command to them; it decides no enabled state. An icon cache
// for a new DPI (start-up icons of another side, WM_DPICHANGED) is built and prepared on a CPU
// worker and swapped in when it arrives; a result older than the latest request, or arriving after
// the window ended, is destroyed unused. Window close, File > Exit and WM_ENDSESSION cancel
// unfinished icon builds and stop the controllers first, then end the run (the message loop's
// WM_QUIT, or the shutdown itself under WM_ENDSESSION). UI thread only.
class MainWindow final : public Window,
                         public controllers::ShellView,
                         public controllers::LogView,
                         public controllers::AboutView {
 public:
  explicit MainWindow(MainWindowContext context);
  MainWindow(const MainWindow&) = delete;
  MainWindow& operator=(const MainWindow&) = delete;
  MainWindow(MainWindow&&) = delete;
  MainWindow& operator=(MainWindow&&) = delete;
  ~MainWindow() override;

  // Creates the window hidden; false on failure.
  [[nodiscard]] bool Create();
  // The controllers it renders and forwards to; set before Show.
  void Attach(controllers::ShellController& shell, controllers::LogController& log,
              controllers::AboutController& about, controllers::ProcessesController& processes,
              controllers::HandlesController& handles,
              controllers::ProcessHandlesController& process_handles);
  void Show(int show_command);
  // The message loop's hook, before TranslateMessage: the accelerators and the dialog keys of
  // the main window and its dialogs. True when `message` was handled.
  [[nodiscard]] bool PreTranslate(MSG& message);
  // What closed the window: window close, File > Exit or WM_ENDSESSION.
  [[nodiscard]] workers::Trigger trigger() const noexcept { return trigger_; }

  // controllers::ShellView.
  void ShowShellState(const controllers::ShellState& state) override;
  void CloseWindow() override;
  // controllers::LogView.
  void ShowLogState(const controllers::LogState& state) override;
  void OpenLogWindow() override;
  void ShowLogLines(const services::LogLines& lines) override;
  // controllers::AboutView.
  void ShowAboutState(const controllers::AboutState& state) override;
  void OpenAbout() override;
  void ShowAboutFacts(const services::AboutLines& lines) override;

  // The Processes tab, the view of ProcessesController.
  [[nodiscard]] ProcessesPage& processes_page() noexcept { return processes_page_; }
  // The Handles tab, the view of HandlesController.
  [[nodiscard]] HandlesPage& handles_page() noexcept { return handles_page_; }
  // The lower pane's Handles view, the view of ProcessHandlesController.
  [[nodiscard]] LowerPane& lower_pane() noexcept { return lower_pane_; }

  // For the GUI tests.
  [[nodiscard]] HWND toolbar() const noexcept { return toolbar_; }
  [[nodiscard]] HWND tabs() const noexcept { return tabs_; }
  [[nodiscard]] HWND notice() const noexcept { return notice_; }
  [[nodiscard]] HWND counters() const noexcept { return counters_; }
  [[nodiscard]] HWND counters_tip() const noexcept { return counters_tip_; }
  [[nodiscard]] const ElevationBanner& banner() const noexcept { return banner_; }
  [[nodiscard]] Dialog* processes_dialog() const noexcept { return dialogs_.open(); }
  [[nodiscard]] HWND background() const noexcept { return background_; }
  [[nodiscard]] HWND paused() const noexcept { return paused_; }
  [[nodiscard]] HWND new_warnings() const noexcept { return new_warnings_; }
  [[nodiscard]] TextWindow* log_window() const noexcept { return log_window_.get(); }
  [[nodiscard]] AboutDialog* about() const noexcept { return about_.get(); }
  [[nodiscard]] const IconCache* icons() const noexcept { return icons_.get(); }
  // Icon caches that arrived from RequestIcons, and those of them swapped in.
  [[nodiscard]] std::uint64_t icon_results() const noexcept { return icon_results_; }
  // RequestIcons' builds; the next request drops the finished ones.
  [[nodiscard]] const std::vector<workers::OperationHandle>& icon_builds() const noexcept {
    return icon_builds_;
  }
  [[nodiscard]] std::uint64_t icon_swaps() const noexcept { return icon_swaps_; }

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override;
  void CreateChildren();
  // False when a menu cannot be created.
  [[nodiscard]] bool CreateMenus();
  // True while the window exists and is not ending: a deferred open runs only then.
  [[nodiscard]] bool Accepting() const noexcept { return hwnd() != nullptr && !quitting_; }
  void CreateToolbar();
  void Layout();  // This, SelectTab and OnDpiChanged: main_window_layout.cpp.
  void OnCommand(CommandId id);
  // `lparam` is the WM_NOTIFY parameter: an NMHDR at the start of the control's structure.
  [[nodiscard]] LRESULT OnNotify(LPARAM lparam);
  [[nodiscard]] LRESULT OnToolbarDraw(NMTBCUSTOMDRAW& draw) const;
  // `dpi` is the window's new DPI, from the message.
  void OnDpiChanged(UINT dpi, const RECT& suggested);
  // Submits the build of a prepared icon cache of `side` to the CPU pool; the result arrives
  // through the dispatcher (SwapIcons). A later request makes this one's result stale; Quit
  // cancels every build not finished.
  void RequestIcons(int side);
  // Swaps in `icons`, the result of request `generation`, applies them and lays out; a stale
  // result, or one after the window ended, is destroyed.
  void SwapIcons(std::unique_ptr<IconCache> icons, std::uint64_t generation);
  void SelectTab(int index);
  // Cancels the icon builds, stops the controllers and closes every dialog: the first step of every
  // way the window ends.
  void Quit(workers::Trigger trigger);

  // The Processes tab's commands and state (main_window_processes.cpp).
  // Runs `id` when it is a command of ProcessesController; false leaves it.
  bool OnProcessesCommand(CommandId id);
  void ShowProcessesState(const controllers::ProcessesState& state);
  // What the menus show of the state; column sets changed lists them again.
  void ShowProcessesMenus(const controllers::ProcessesState& state, bool column_sets_changed);
  // CPU and Commit, and the reason of a failed read as the part's tooltip.
  void ShowCounters();
  void ShowCountersTip(std::wstring reasons);
  void CreateCounters();
  // The Handles tab's and the lower pane's commands and state (main_window_handles.cpp).
  // Runs `id` when it is a command of HandlesController or ProcessHandlesController; false leaves
  // it.
  bool OnHandlesCommand(CommandId id);
  void ShowHandlesState(const controllers::HandlesState& state);
  // The lower pane's controller follows the selection and whether the pane shows.
  void FollowSelection();
  // The type icons of both handle lists and the Handles tab's generic icon, in the theme's ink.
  void ApplyHandleIcons(bool dark);
  // View > Show Lower Pane and Lower Pane, and the Find menu, into the menu bar `bar`, whose last
  // menu is View.
  void AddHandlesMenus(HMENU bar);
  // Whether each handle view shows: its tab selected, the lower pane on, the window not minimized.
  void ShowHandleViews();
  // The Handles page, made when its tab is first selected, in the theme and metrics of the moment;
  // null on failure.
  [[nodiscard]] HWND CreateHandlesPage();
  // Shows or hides the lower pane as the state says; after the first show, a pane shown that is not
  // made yet is made first.
  void PlaceLowerPane();
  // True for a key the focused control takes before the accelerators: Space in a text field or on
  // a button, Ctrl+H in a text field.
  [[nodiscard]] static bool FocusTakes(const MSG& message);
  // True for the auto-repeat of a held shortcut (detail::kShortcuts), which runs once per press:
  // the message is dropped.
  [[nodiscard]] static bool RepeatsShortcut(const MSG& message);

  // Rendering (main_window_view.cpp).
  void SwitchTheme(bool dark);
  // The banner of an unelevated run, made when first shown.
  void ShowBanner(bool shown);
  void ApplyIcons();
  void SetMenuItem(CommandId id, bool enabled, std::optional<bool> checked);
  void SetTool(CommandId id, bool enabled);
  void ShowNotice(const std::optional<controllers::Notice>& notice);
  void UpdateCounts();
  // Runs `task` from the next loop turn while this window exists, timed under `name`.
  void Defer(TaskName name, std::function<void()> task);

  MainWindowContext context_;
  Metrics metrics_;
  std::unique_ptr<IconCache> icons_;
  WindowIcons window_icons_;
  wil::unique_haccel accelerators_;
  HMENU menu_ = nullptr;         // Owned by the window once set.
  HMENU column_sets_ = nullptr;  // View > Column Sets, in menu_.
  HWND toolbar_ = nullptr;
  int tool_button_ = 0;  // The toolbar button height ApplyIcons set.
  HWND tabs_ = nullptr;
  ProcessesPage processes_page_;
  HandlesPage handles_page_;
  LowerPane lower_pane_;
  // processes_page_'s window; every other tab's page, the Handles page included, is made when its
  // tab is first selected.
  std::array<HWND, kTabCount> pages_{};
  ElevationBanner banner_;
  HWND counters_ = nullptr;
  std::wstring counters_text_;
  HWND counters_tip_ = nullptr;  // Owned by the window; made for the first failed read.
  HWND notice_ = nullptr;
  HWND background_ = nullptr;
  HWND paused_ = nullptr;
  HWND new_warnings_ = nullptr;
  std::unique_ptr<TextWindow> log_window_;
  std::unique_ptr<AboutDialog> about_;
  ProcessesDialogs dialogs_;
  controllers::ShellController* shell_ = nullptr;
  controllers::LogController* log_ = nullptr;
  controllers::AboutController* about_controller_ = nullptr;
  controllers::ProcessesController* processes_ = nullptr;
  controllers::HandlesController* handles_ = nullptr;
  controllers::ProcessHandlesController* process_handles_ = nullptr;
  controllers::ShellState shell_state_;
  controllers::LogState log_state_;
  controllers::AboutState about_state_;
  controllers::ProcessesState processes_state_;
  controllers::HandlesState handles_state_;
  std::size_t lower_background_ = 0;  // The lower pane's query, while it runs.
  int tab_ = 0;                       // The tab selected.
  bool minimized_ = false;
  bool first_shown_ = false;  // The first show's deferred task ran: the lower pane can be made.
  bool lower_pane_failed_ = false;  // Its creation failed and was logged: not tried again.
  std::optional<bool> dark_;        // The theme applied; none before the first state.
  std::uintptr_t notice_timer_ = 0;
  std::uint64_t icon_generation_ = 0;                  // The latest RequestIcons.
  std::vector<workers::OperationHandle> icon_builds_;  // Unfinished RequestIcons; Quit cancels.
  std::uint64_t icon_results_ = 0;
  std::uint64_t icon_swaps_ = 0;
  workers::Trigger trigger_ = workers::Trigger::kWindowClose;
  bool quitting_ = false;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // Expires with the window object.
};

}  // namespace qi::ui
