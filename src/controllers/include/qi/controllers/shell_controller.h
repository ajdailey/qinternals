#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "qi/controllers/controller_base.h"
#include "qi/controllers/notice.h"
#include "qi/services/file_service.h"
#include "qi/services/operation.h"
#include "qi/services/restart_service.h"
#include "qi/services/settings_service.h"

namespace qi::controllers {

// The main window's own commands, in its enablement table (shell_controller.cpp). The toolbar's
// fixed set follows the theme commands, but for Pause Updates (ProcessesController); each stays
// disabled until the batch that implements it replaces its rule.
enum class ShellCommand : std::uint8_t {
  kExit,         // File > Exit.
  kThemeLight,   // View > Theme > Light.
  kThemeDark,    // View > Theme > Dark.
  kThemeSystem,  // View > Theme > System.
  kOpenCapture,
  kSaveCapture,
  kCapture,  // Start or Stop Capture.
  kAutoscroll,
  kClear,
  kFilter,
  kHighlight,
  kFindHandle,
  kUnlock,
  kProperties,
  kKill,
  kRestartAsAdministrator,  // File > Restart as Administrator, and the banner's button.
  kHideBanner,              // The banner's close button.
  kOpenFileLocation,        // The Module context menu's Open File Location.
};
inline constexpr std::size_t kShellCommandCount = 18;

using ShellEnablement = Enablement<ShellCommand, kShellCommandCount>;

// The main window's model state, which the view renders.
struct ShellState {
  services::ThemeChoice theme = services::ThemeChoice::kSystem;
  bool dark = false;            // The theme the windows draw: System resolved by the app mode.
  bool dark_available = false;  // The dark-mode interfaces probed available at start.
  bool banner = false;          // The banner of an unelevated run shows.
  std::optional<Notice> notice;
  std::size_t busy_count = 0;
  std::size_t background_count = 0;
  ShellEnablement enablement;

  friend bool operator==(const ShellState&, const ShellState&) = default;
};

// The main window as its controller drives it. Called on the controller thread only.
class ShellView {
 public:
  ShellView() = default;
  ShellView(const ShellView&) = delete;
  ShellView& operator=(const ShellView&) = delete;
  ShellView(ShellView&&) = delete;
  ShellView& operator=(ShellView&&) = delete;
  virtual ~ShellView() = default;

  // Called when any field of the state changes.
  virtual void ShowShellState(const ShellState& state) = 0;
  // File > Exit: closes the main window, which runs the ordered shutdown.
  virtual void CloseWindow() = 0;
};

// What the start-up read of this run.
struct ShellFacts {
  bool dark_available = false;  // The dark-mode interfaces probed available.
  bool elevated = false;
};

// The main window's controller: the theme (Light, Dark, or System resolved by Windows' app mode),
// the notice area, File > Exit, the toolbar's enablement, and the elevated restart with the banner
// that offers it in an unelevated run. Confined to the controller thread; the services and `view`
// outlive it. Without the dark-mode interfaces the theme is Light: Dark and System are disabled and
// one notice says so.
//
// Restart as Administrator writes the settings, starts the elevated instance, and closes the window
// once that instance's window shows; a failure on the way is a notice, and the window stays.
class ShellController final : public ControllerBase, public Notices {
 public:
  ShellController(services::SettingsService& service, services::RestartService& restart,
                  services::FileService& files, ShellView& view, ShellFacts facts);
  ShellController(const ShellController&) = delete;
  ShellController& operator=(const ShellController&) = delete;
  ShellController(ShellController&&) = delete;
  ShellController& operator=(ShellController&&) = delete;
  ~ShellController();

  // Shows the initial state; under System, reads the app mode.
  void Start();
  // Shutdown step 1: every command disabled, the app-mode read canceled, and no result applied
  // from here on. Idempotent.
  void Stop();

  void Exit();
  void SelectTheme(services::ThemeChoice theme);
  void RestartAsAdministrator();
  // For the rest of the run.
  void HideBanner();
  // Shows the file at `path`, a drive or UNC path, in its folder; a failure is a notice. An empty
  // path does nothing.
  void OpenFileLocation(std::wstring path);
  // Windows announced an app-mode change (WM_SETTINGCHANGE "ImmersiveColorSet"): under System,
  // reads the app mode again and publishes the raised background count.
  void AppModeChanged();
  // Clears the notice with `serial`; a later notice stays.
  void DismissNotice(std::uint64_t serial);

  void Notify(NoticeKind kind, std::wstring detail, bool warning) override;

  [[nodiscard]] const ShellState& state() const noexcept { return published_; }

  // What the enablement rules (shell_controller.cpp) read.
  struct EnablementInputs {
    bool stopped = false;
    bool dark_available = false;
    bool elevated = false;
    bool restarting = false;  // A restart in flight, or done: the window is closing.
    bool opening = false;     // An Open File Location in flight.
  };

 private:
  void ReadAppMode();
  void OnAppMode(std::uint64_t generation, Result<bool> dark);
  // A failed save is a warning notice, one until a save succeeds, which clears it.
  void OnSaves(std::uint64_t generation, const services::SaveState& state);
  void OnFlushed(std::uint64_t generation, const Result<void>& saved);
  void OnRestarted(std::uint64_t generation, const Result<void>& started);
  [[nodiscard]] bool Enabled(ShellCommand command) const;
  void Publish();

  services::SettingsService& service_;
  services::RestartService& restart_service_;
  services::FileService& files_;
  ShellView& view_;
  ShellFacts facts_;
  bool banner_;
  bool restarted_ = false;
  bool started_ = false;
  services::ThemeChoice theme_ = services::ThemeChoice::kSystem;
  bool app_dark_ = false;
  std::optional<Notice> notice_;
  std::uint64_t next_serial_ = 1;
  services::Ticket app_mode_;
  services::Ticket restart_;  // The flush or the launch in flight.
  services::Ticket file_location_;
  ShellState published_;
};

}  // namespace qi::controllers
