// The GUI tests' fixture: an App over real shell services in a temporary portable folder and the
// real process service over mock processes (mock_processes.h), a fake launcher, the message pump,
// ModalStackingCheck over every test, and the stall check (no UI task over 100 ms; a failure names
// each stalled task). Each test runs on the test's main thread, which is the UI thread; the window
// opens from a dispatched task, as in qinternals.exe, so its creation is one timed UI task. With
// QI_GUI_WATCHDOG=1 in the environment, a DispatchWatchdog captures the UI thread's stack during a
// stall, and the stall check's failure prints it. With QI_GUI_STALLS set, a test that plants no
// stall writes its stalls to the stall file (stall_file.h) instead of failing on them, and a GDI
// count test writes a count that moved. QI_GUI_SETTLE_HOLD_MS sets SettleGdi's hold for a
// diagnostic run.

#pragma once

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "counting_counters.h"
#include "counting_network.h"
#include "enricher_fakes.h"
#include "gdi_settle.h"
#include "mock_processes.h"
#include "qi/enrich/enricher.h"
#include "qi/history/ambient_refresh.h"
#include "qi/log/log.h"
#include "qi/services/handle_service.h"
#include "qi/services/launcher.h"
#include "qi/services/module_service.h"
#include "qi/services/shell_services.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"
#include "qi/settings/store.h"
#include "qi/test_support/gdi_user_count_guard.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/ui/app.h"
#include "qi/ui/color_chooser.h"
#include "qi/ui/modal_shells.h"
#include "qi/ui/processes_page.h"
#include "qi/ui/win32_dispatcher.h"
#include "qi/workers/dispatch_watchdog.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"
#include "stall_file.h"

namespace qi::ui::test {

inline constexpr std::chrono::milliseconds kBound{30000};

// `owned`, with its address kept in `kept`.
template <typename T>
[[nodiscard]] std::unique_ptr<T> Kept(T*& kept, std::unique_ptr<T> owned) {
  kept = owned.get();
  return owned;
}

// Records every target it is asked to open, without opening it.
class FakeLauncher final : public services::Launcher {
 public:
  [[nodiscard]] Result<void> Open(const std::wstring& target) override;
  [[nodiscard]] Result<void> ShowInFolder(const std::wstring& path) override;
  // Records the arguments and fails as a declined prompt does.
  [[nodiscard]] Result<services::OwnedProcess> RunElevated(const std::wstring& program,
                                                           const std::wstring& arguments) override;
  [[nodiscard]] std::vector<std::wstring> opened();
  [[nodiscard]] std::vector<std::wstring> elevated();
  // The files ShowInFolder was asked for.
  [[nodiscard]] std::vector<std::wstring> shown();

 private:
  std::mutex mutex_;
  std::vector<std::wstring> opened_;
  std::vector<std::wstring> elevated_;
  std::vector<std::wstring> shown_;
};

// Answers with the color the test set, or none, without a dialog.
class FakeColorChooser final : public ColorChooser {
 public:
  [[nodiscard]] std::optional<snapshot::Rgb> Choose(HWND /*owner*/, snapshot::Rgb initial,
                                                    ModalShells& /*modals*/) override {
    initial_ = initial;
    ++calls_;
    return answer_;
  }
  void set_answer(std::optional<snapshot::Rgb> answer) noexcept { answer_ = answer; }
  [[nodiscard]] snapshot::Rgb initial() const noexcept { return initial_; }
  [[nodiscard]] int calls() const noexcept { return calls_; }

 private:
  std::optional<snapshot::Rgb> answer_;
  snapshot::Rgb initial_ = 0;
  int calls_ = 0;
};

// QCaret's ModalStackingCheck for Win32: while it lives, a WH_CALLWNDPROCRET hook on this thread
// records a top-level window that shows (WM_WINDOWPOSCHANGED with SWP_SHOWWINDOW) while a
// registered modal is visible and is not owned by the innermost one. The hook runs inside the
// show, so the modal state it reads is the state at the show. Windows of other threads are not
// seen; every QInternals window lives on the UI thread. End adds each visible window left
// disabled with no visible, enabled window it owns. Tooltips and menus are left out. One at a
// time per thread.
class ModalStackingCheck {
 public:
  explicit ModalStackingCheck(const ModalShells& modals);
  ModalStackingCheck(const ModalStackingCheck&) = delete;
  ModalStackingCheck& operator=(const ModalStackingCheck&) = delete;
  ModalStackingCheck(ModalStackingCheck&&) = delete;
  ModalStackingCheck& operator=(ModalStackingCheck&&) = delete;
  ~ModalStackingCheck();

  // The violations recorded, then the end-of-test check's.
  [[nodiscard]] std::vector<std::wstring> End();
  // Records `window` showing now; the hook calls it.
  void Shown(HWND window);

 private:
  const ModalShells* modals_;
  wil::unique_hhook hook_;
  std::vector<std::wstring> violations_;
};

// Runs the message loop until `done`, checked each time the queue is empty, holds or `bound`
// passes; true when it held. WM_QUIT is consumed and recorded (quit()).
bool Pump(const std::function<bool()>& done, std::chrono::milliseconds bound = kBound);
// Pump, with `done` also checked after each message: it sees a state that a later message replaces
// before the queue empties, such as rows shown for one update interval while the UI thread stays
// busy.
bool PumpEach(const std::function<bool()>& done, std::chrono::milliseconds bound = kBound);
// Holds the calling thread for `duration` without a wait call.
void Spin(std::chrono::milliseconds duration);
// Runs the message loop for `duration`.
void PumpFor(std::chrono::milliseconds duration);
// True once a WM_QUIT has been pumped.
[[nodiscard]] bool quit();
// `guard`'s GDI and USER deltas ("unread" when a count failed), the number of this thread's
// tooltips shown and the steady-clock microseconds, for a failure message.
[[nodiscard]] std::wstring CountState(const test_support::GdiUserCountGuard& guard);

// A bitmap's pixels, copied once (GetDIBits, 32 bits, top-down), so a read makes no GDI call.
class Pixels {
 public:
  Pixels() = default;
  // `bitmap`, selected into no DC, of `size`; empty when the copy fails.
  Pixels(HBITMAP bitmap, SIZE size);

  [[nodiscard]] bool empty() const noexcept { return bits_.empty(); }
  // The pixel at (`x`, `y`); CLR_INVALID outside the bitmap or when empty.
  [[nodiscard]] COLORREF At(int x, int y) const;

 private:
  SIZE size_{};
  std::vector<std::uint32_t> bits_;
};

// `window` as it painted, non-client part included, read in screen coordinates. Runs every
// pending paint of the top-level window and its children (RedrawWindow, RDW_UPDATENOW), then
// copies the window DC (BitBlt): the pixels WM_NCPAINT and WM_PAINT drew. No WM_PRINT is sent.
// Assumed, not measured: the copy reads the window's DWM redirection surface, so a window
// covering it on the screen does not change the copy. Empty for a null or destroyed `window`.
class CapturedWindow {
 public:
  explicit CapturedWindow(HWND window);

  // False when the copy failed.
  [[nodiscard]] bool ok() const noexcept { return !pixels_.empty(); }
  // The pixel at `point`; CLR_INVALID outside the window or after a failed copy.
  [[nodiscard]] COLORREF At(POINT point) const;

 private:
  RECT frame_{};
  Pixels pixels_;
};

// The App of one test, with its log, workers, dispatcher and settings folder. `theme` is the
// view.theme the settings file holds at start.
class GuiTest : public ::testing::Test {
 protected:
  void SetUp() override;
  void TearDown() override;

  // Starts the App, opens its window from a dispatched task and pumps until the Processes tab's
  // controls have their accessible names and the window holds icons of its DPI's side; call once
  // per test, after setting what the start reads.
  void Start(settings::ThemeSetting theme = settings::ThemeSetting::kLight);
  // Whether the next Start's run is elevated; it is unless set.
  void set_elevated(bool elevated) noexcept { elevated_ = elevated; }
  [[nodiscard]] FakeColorChooser& colors() noexcept { return colors_; }
  // The processes the next snapshot lists; no timer takes one until StartTimer.
  [[nodiscard]] MockSystem& processes() { return *mock_system_; }
  // Takes one ambient snapshot on a worker and pumps until the Processes tab shows it.
  void TakeSnapshot();
  // Takes a snapshot every `interval` from now on.
  void StartTimer(std::chrono::milliseconds interval) { ambient_->Start(interval); }
  [[nodiscard]] ProcessesPage& page() { return app_->window().processes_page(); }
  // Posts a command to the main window as its menu does.
  void Command(int id);
  // Sends a command to the main window and returns once the window handled it.
  void SendCommand(int id);
  // The stalls TearDown expects: a planted stall raises it.
  void ExpectStalls(std::uint64_t stalls) { expected_stalls_ = stalls; }
  // The reading a GDI count assertion checks, of `guard` taken at `guard_at`: under QI_GUI_STALLS
  // a delta other than 0 goes to the stall file at tear-down, so the gate lists the GDI objects
  // created and not destroyed, or destroyed and not created, in between.
  void RecordGdiReading(const test_support::GdiUserCountGuard& guard,
                        Stall::Clock::time_point guard_at);
  // Pumps until the launch hold and every busy operation have ended.
  void Settle();
  // Settle, then runs every pending paint of this thread's windows (RDW_UPDATENOW).
  void Quiesce();
  [[nodiscard]] App& app() { return *app_; }
  [[nodiscard]] log::Log& log() { return *log_; }
  // The files every signature, version and header check reads: no test asks a server. Each file is
  // signed by "Mock Signer" until a test says otherwise.
  [[nodiscard]] enrich::test::FakeFiles& files() { return *files_; }
  [[nodiscard]] FakeLauncher& launcher() { return *launcher_; }
  // What qinternals.conf holds now, as the next run reads it.
  [[nodiscard]] settings::Settings SavedSettings() {
    return settings::SettingsStore(*location_, *log_).Load();
  }
  // The App's NetworkService: the real one, counted.
  [[nodiscard]] CountingNetwork& network() { return *network_; }
  // The App's NetworkCountersService: the real one over a scripted source, counted; elevated as
  // set_elevated says.
  [[nodiscard]] CountingCounters& counters() { return *counters_; }
  // Likewise its DiskCountersService.
  [[nodiscard]] CountingDiskCounters& disk_counters() { return *disk_counters_; }
  [[nodiscard]] Win32Dispatcher& dispatcher() { return *dispatcher_; }
  [[nodiscard]] workers::Workers& workers() { return *workers_; }
  // The side of the icons the start-up load produced.
  [[nodiscard]] int start_icon_side() const { return start_icon_side_; }
  // The triggers the App's WM_ENDSESSION callback received.
  [[nodiscard]] const std::vector<workers::Trigger>& end_sessions() const { return end_sessions_; }

 private:
  std::optional<test_support::ScopedTempDir> folder_;
  std::unique_ptr<log::Log> log_;
  std::unique_ptr<workers::Workers> workers_;
  std::unique_ptr<Win32Dispatcher> dispatcher_;
  test_support::RecordingLogSink watchdog_log_;
  std::optional<workers::DispatchWatchdog> watchdog_;
  std::shared_ptr<FakeLauncher> launcher_ = std::make_shared<FakeLauncher>();
  FakeColorChooser colors_;
  bool elevated_ = true;
  std::unique_ptr<settings::SettingsLocation> location_;
  std::unique_ptr<settings::SettingsStore> store_;
  std::shared_ptr<MockSystem> mock_system_ = std::make_shared<MockSystem>();
  std::unique_ptr<history::AmbientRefresh> ambient_;
  std::shared_ptr<UiProbe> probe_;  // Once the worker's probe ended; the App takes its contents.
  std::shared_ptr<enrich::test::FakeFiles> files_ = std::make_shared<enrich::test::FakeFiles>();
  std::unique_ptr<enrich::Enricher> enricher_;
  // As probe_; the App takes them.
  std::unique_ptr<services::HandleService> handles_;
  std::unique_ptr<services::ModuleService> modules_;
  std::unique_ptr<services::NetworkService> network_service_;
  CountingNetwork* network_ = nullptr;    // The App's, from Start.
  CountingCounters* counters_ = nullptr;  // Likewise.
  CountingDiskCounters* disk_counters_ = nullptr;
  std::unique_ptr<App> app_;
  std::unique_ptr<ModalStackingCheck> stacking_;
  std::vector<workers::Trigger> end_sessions_;
  int start_icon_side_ = 0;
  std::optional<bool> opened_;  // App::Open's result, once the open task ran.
  std::uint64_t expected_stalls_ = 0;
  std::optional<std::filesystem::path> stall_file_;
  ClockMark mark_{};
  std::vector<GdiDrift> drifts_;
  bool shut_down_ = false;
};

}  // namespace qi::ui::test
