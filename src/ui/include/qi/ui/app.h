#pragma once

#include <windows.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "qi/controllers/about_controller.h"
#include "qi/controllers/handles_controller.h"
#include "qi/controllers/log_controller.h"
#include "qi/controllers/modules_controller.h"
#include "qi/controllers/network_controller.h"
#include "qi/controllers/process_handles_controller.h"
#include "qi/controllers/process_modules_controller.h"
#include "qi/controllers/processes_controller.h"
#include "qi/controllers/shell_controller.h"
#include "qi/controllers/signatures_controller.h"
#include "qi/controllers/symbols_controller.h"
#include "qi/native/probes.h"
#include "qi/native/windows_build.h"
#include "qi/services/disk_counters_service.h"
#include "qi/services/dotnet_service.h"
#include "qi/services/file_facts_service.h"
#include "qi/services/handle_service.h"
#include "qi/services/module_service.h"
#include "qi/services/network_counters_service.h"
#include "qi/services/network_service.h"
#include "qi/services/process_service.h"
#include "qi/services/shell_services.h"
#include "qi/ui/accessible_names.h"
#include "qi/ui/busy_cursor.h"
#include "qi/ui/color_chooser.h"
#include "qi/ui/icons.h"
#include "qi/ui/main_window.h"
#include "qi/ui/modal_shells.h"
#include "qi/ui/theme.h"
#include "qi/ui/win32_dispatcher.h"
#include "qi/workers/shutdown.h"

namespace qi::ui_native {
class DarkMode;
}  // namespace qi::ui_native

namespace qi::ui {

// What the GUI prepares at start, on a worker: the dark-mode interfaces, the Common Controls
// version, the UI icons and the annotation service.
struct UiProbe {
  UiProbe();
  UiProbe(UiProbe&& other) noexcept;
  UiProbe& operator=(UiProbe&& other) noexcept;
  UiProbe(const UiProbe&) = delete;
  UiProbe& operator=(const UiProbe&) = delete;
  ~UiProbe();

  std::unique_ptr<ui_native::DarkMode> dark_mode;  // Never null.
  native::ProbeResult result;                      // For the probe report.
  std::wstring common_controls;
  std::unique_ptr<IconCache> icons;          // LoadStartIcons.
  WindowIcons window_icons;                  // LoadWindowIcons at the system DPI.
  wil::unique_mta_usage_cookie annotations;  // LoadAnnotationService.
};

// The GUI's start-up probe (ui_native::ProbeDarkMode, CommonControlsVersion), icon load
// (LoadStartIcons) and the loads that would hold the UI thread (LoadFontCaches,
// LoadAnnotationService). Blocks: call it from a worker, once.
[[nodiscard]] UiProbe ProbeUi(std::optional<native::WindowsBuild> build);

// What the start-up worker read of this run.
struct AppFacts {
  std::wstring own_sid;  // This program's user; empty when it could not be read.
  bool elevated = false;
};

// The services the App's controllers use beside the shell's.
struct AppServices {
  std::unique_ptr<services::ProcessService> processes;
  std::unique_ptr<services::HandleService> handles;
  std::unique_ptr<services::ModuleService> modules;
  std::unique_ptr<services::DotNetService> dot_net;
  std::unique_ptr<services::FileFactsService> files;
  // MakeNetworkService's, MakeNetworkCountersService's and MakeDiskCountersService's; they go after
  // Workers' join and before the Workers object, which the App's place in RunProgram gives them.
  std::unique_ptr<services::NetworkService> network;
  std::unique_ptr<services::NetworkCountersService> counters;    // The Processes and Network tabs'.
  std::unique_ptr<services::DiskCountersService> disk_counters;  // The Processes tab's.
};

// The GUI of qinternals.exe: the theme, the modal register, the busy cursor, the main window and
// the shell, processes, handles, modules, lower pane, network, signatures, log, About and
// Options > Symbols controllers over their services. Created on the UI thread after start-up;
// destroyed after Workers' shutdown, since queued tasks use the services. UI thread only.
class App {
 public:
  // `dispatcher`, `worker_pool` and `colors` outlive the App; `end_session` runs the ordered
  // shutdown under WM_ENDSESSION.
  App(Win32Dispatcher& dispatcher, workers::Workers& worker_pool, services::ShellServices shell,
      AppServices services, ColorChooser& colors, UiProbe probe, AppFacts facts,
      std::function<void(workers::Trigger)> end_session);
  App(const App&) = delete;
  App& operator=(const App&) = delete;
  App(App&&) = delete;
  App& operator=(App&&) = delete;
  ~App();

  // Creates the main window, starts the controllers, shows the window and holds the busy cursor
  // for kLaunchHold. False when the window cannot be created.
  [[nodiscard]] bool Open(int show_command);
  // Shutdown step 1: every controller stopped. Idempotent.
  void Stop();
  [[nodiscard]] workers::Trigger trigger() const noexcept { return window_.trigger(); }
  [[nodiscard]] bool PreTranslate(MSG& message) { return window_.PreTranslate(message); }

  [[nodiscard]] MainWindow& window() noexcept { return window_; }
  [[nodiscard]] controllers::ShellController& shell() noexcept { return shell_; }
  [[nodiscard]] controllers::LogController& log() noexcept { return log_; }
  [[nodiscard]] controllers::AboutController& about() noexcept { return about_; }
  [[nodiscard]] controllers::SymbolsController& symbols() noexcept { return symbols_; }
  [[nodiscard]] controllers::ProcessesController& processes() noexcept { return processes_; }
  [[nodiscard]] controllers::HandlesController& handles() noexcept { return handles_; }
  [[nodiscard]] controllers::ProcessHandlesController& process_handles() noexcept {
    return process_handles_;
  }
  [[nodiscard]] controllers::ModulesController& modules() noexcept { return modules_; }
  [[nodiscard]] controllers::ProcessModulesController& process_modules() noexcept {
    return process_modules_;
  }
  [[nodiscard]] controllers::NetworkController& network() noexcept { return network_; }
  [[nodiscard]] controllers::SignaturesController& signatures() noexcept { return signatures_; }
  [[nodiscard]] ModalShells& modals() noexcept { return modals_; }
  [[nodiscard]] BusyCursor& busy() noexcept { return busy_; }
  [[nodiscard]] Theme& theme() noexcept { return theme_; }

 private:
  wil::unique_mta_usage_cookie annotations_;  // First: outlives the window's AccessibleNames.
  services::ShellServices shell_services_;
  AppServices services_;
  std::unique_ptr<ui_native::DarkMode> dark_mode_;
  bool dark_available_;
  Theme theme_;
  ModalShells modals_;
  BusyCursor busy_;
  MainWindow window_;
  controllers::ShellController shell_;
  controllers::LogController log_;
  controllers::AboutController about_;
  controllers::SymbolsController symbols_;
  controllers::SignaturesController signatures_;  // Before the lists, whose checks it runs.
  controllers::ProcessesController processes_;
  controllers::HandlesController handles_;
  controllers::ProcessHandlesController process_handles_;
  controllers::ModulesController modules_;
  controllers::ProcessModulesController process_modules_;
  controllers::NetworkController network_;
  bool stopped_ = false;
};

}  // namespace qi::ui
