#include "qi/ui/app.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "qi/native/probes.h"
#include "qi/ui/accessible_names.h"
#include "qi/ui/icons.h"
#include "qi/ui/metrics.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui_native/dark_mode.h"

namespace qi::ui {

UiProbe::UiProbe() = default;
UiProbe::UiProbe(UiProbe&& other) noexcept = default;
UiProbe& UiProbe::operator=(UiProbe&& other) noexcept = default;
UiProbe::~UiProbe() = default;

UiProbe ProbeUi(std::optional<native::WindowsBuild> build) {
  ui_native::DarkModeProbe dark = ui_native::ProbeDarkMode(build);
  UiProbe probe;
  probe.dark_mode = std::move(dark.interfaces);
  probe.result = std::move(dark.result);
  probe.common_controls = ui_native::CommonControlsVersion();
  probe.icons = LoadStartIcons();
  probe.window_icons = LoadWindowIcons(GetDpiForSystem());
  LoadFontCaches();
  probe.annotations = LoadAnnotationService();
  return probe;
}

App::App(Win32Dispatcher& dispatcher, workers::Workers& worker_pool, services::ShellServices shell,
         AppServices services, ColorChooser& colors, UiProbe probe, AppFacts facts,
         std::function<void(workers::Trigger)> end_session)
    : annotations_(std::move(probe.annotations)),
      shell_services_(std::move(shell)),
      services_(std::move(services)),
      dark_mode_(std::move(probe.dark_mode)),
      dark_available_(probe.result.status == native::ProbeStatus::kAvailable),
      theme_(*dark_mode_, dispatcher),
      modals_(dispatcher),
      busy_(dispatcher),
      window_(MainWindowContext{.dialogs = {.theme = &theme_,
                                            .modals = &modals_,
                                            .busy = &busy_,
                                            .dispatcher = &dispatcher},
                                .workers = &worker_pool,
                                .colors = &colors,
                                .common_controls = std::move(probe.common_controls),
                                .columns = shell_services_.settings->processes_view().columns,
                                .start_icons = std::move(probe.icons),
                                .start_window_icons = std::move(probe.window_icons),
                                .end_session = std::move(end_session)}),
      shell_(*shell_services_.settings, *shell_services_.restart, *shell_services_.files, window_,
             {.dark_available = dark_available_, .elevated = facts.elevated}),
      log_(*shell_services_.log, window_, shell_),
      about_(*shell_services_.about, window_, shell_),
      symbols_(*shell_services_.symbols, window_.symbols(), shell_),
      signatures_(*services_.files, *shell_services_.settings, shell_, window_, LoadVerdicts()),
      processes_(*services_.processes, *services_.dot_net, *services_.files, *services_.counters,
                 *services_.disk_counters, *shell_services_.settings, signatures_, shell_,
                 window_.processes_page(),
                 {.idle = Text(IDS_PSEUDO_IDLE), .interrupts = Text(IDS_PSEUDO_INTERRUPTS)},
                 std::move(facts.own_sid)),
      handles_(*services_.handles, window_.handles_page()),
      process_handles_(*services_.handles, window_.handles_pane()),
      modules_(*services_.modules, window_.modules_page(),
               services::ModuleQuery{
                   .pattern = {}, .pid = std::nullopt, .process = {}, .failed_processes = true},
               &signatures_),
      process_modules_(*services_.modules, *services_.files, signatures_, window_.modules_pane()),
      network_(*services_.network, *services_.counters, window_.network_page(), shell_,
               *shell_services_.settings, shell_services_.settings->processes_view().interval,
               shell_services_.settings->network_view()) {}

App::~App() { Stop(); }

bool App::Open(int show_command) {
  const INITCOMMONCONTROLSEX classes{.dwSize = sizeof(INITCOMMONCONTROLSEX),
                                     .dwICC = ICC_BAR_CLASSES | ICC_TAB_CLASSES |
                                              ICC_LISTVIEW_CLASSES | ICC_LINK_CLASS |
                                              ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS};
  static_cast<void>(InitCommonControlsEx(&classes));
  if (!window_.Create()) {
    return false;
  }
  window_.Attach(shell_, log_, about_, processes_, handles_, process_handles_, modules_,
                 process_modules_, network_, signatures_);
  window_.AttachSymbols(symbols_);
  shell_.Start();
  log_.Start();
  about_.Start();
  symbols_.Start();
  processes_.Start();
  handles_.Start();
  process_handles_.Start();
  modules_.Start();
  process_modules_.Start();
  network_.Start();
  signatures_.Start([this](const services::SignatureOptions& options) {
    processes_.SetSignatures(options);
    modules_.SetSignatures(options);
    process_modules_.SetSignatures(options);
  });
  busy_.Hold(kLaunchHold);
  window_.Show(show_command);
  return true;
}

void App::Stop() {
  if (stopped_) {
    return;
  }
  stopped_ = true;
  shell_.Stop();
  log_.Stop();
  about_.Stop();
  symbols_.Stop();
  processes_.Stop();
  handles_.Stop();
  process_handles_.Stop();
  modules_.Stop();
  process_modules_.Stop();
  network_.Stop();
  signatures_.Stop();
}

}  // namespace qi::ui
