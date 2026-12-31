#include "program.h"

#include <wil/resource.h>
#include <windows.h>

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_source.h"
#include "qi/enrich/symbol_downloader.h"
#include "qi/enrich/symbol_engine.h"
#include "qi/etw/clean_stale.h"
#include "qi/history/ambient_refresh.h"
#include "qi/log/command_line.h"
#include "qi/log/log.h"
#include "qi/native/console_output.h"
#include "qi/native/elevation.h"
#include "qi/native/probes.h"
#include "qi/native/processes.h"
#include "qi/native/restart_event.h"
#include "qi/native/scoped_privilege.h"
#include "qi/native/symbol_helper.h"
#include "qi/native/threads.h"
#include "qi/services/disk_counters_service.h"
#include "qi/services/dotnet_service.h"
#include "qi/services/file_facts_service.h"
#include "qi/services/handle_service.h"
#include "qi/services/module_service.h"
#include "qi/services/network_counters_service.h"
#include "qi/services/network_service.h"
#include "qi/services/process_service.h"
#include "qi/services/shell_services.h"
#include "qi/services/symbol_service.h"
#include "qi/snapshot/dotnet_detector.h"
#include "qi/snapshot/process_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/snapshot/system_snapshotter.h"
#include "qi/startup/startup.h"
#include "qi/startup/usage.h"
#include "qi/ui/app.h"
#include "qi/ui/color_chooser.h"
#include "qi/ui/com_security.h"
#include "qi/ui/explorer_launcher.h"
#include "qi/ui/win32_dispatcher.h"
#include "qi/ui/win32_gui_resources.h"
#include "qi/workers/dispatch_watchdog.h"
#include "qi/workers/operation.h"
#include "qi/workers/process_reads.h"
#include "qi/workers/workers.h"

namespace {

constexpr int kExitOk = 0;
constexpr int kExitNoWindow = 1;

// What the start-up worker hands the UI thread; kept until the process returns, after the App and
// the workers' join, since the services point into it.
struct StartedGui {
  // SeDebugPrivilege, enabled for the process life; first, so it outlives `ambient`.
  std::optional<qi::native::ScopedPrivilege> debug_privilege;
  qi::startup::Started started;
  // Before `symbols`, which uses it.
  std::unique_ptr<qi::enrich::SymbolDownloader> downloader;
  std::unique_ptr<qi::enrich::SymbolEngine> symbols;
  std::wstring probe_report;
  qi::ui::UiProbe ui;
  qi::ui::AppFacts facts;
  std::unique_ptr<qi::history::AmbientRefresh> ambient;
  // The program's one: every signature, version and header check shares its cache and its threads.
  std::unique_ptr<qi::enrich::Enricher> enricher;
  std::unique_ptr<qi::services::HandleService> handles;
  std::unique_ptr<qi::services::ModuleService> modules;
  std::unique_ptr<qi::services::DotNetService> dot_net;
  std::unique_ptr<qi::services::FileFactsService> files;
  std::unique_ptr<qi::services::NetworkService> network;
  std::unique_ptr<qi::services::NetworkCountersService> counters;
  std::unique_ptr<qi::services::DiskCountersService> disk_counters;

  // Makes `ambient` over the sources `report` allows; the process list chosen goes into it.
  void MakeAmbient(qi::native::ProbeReport& report, qi::workers::Workers& workers,
                   qi::LogSink& log) {
    ambient = std::make_unique<qi::history::AmbientRefresh>(
        workers, log,
        std::make_unique<qi::snapshot::ProcessSnapshotter>(
            qi::snapshot::ChooseProcessList(report, log),
            qi::snapshot::ChooseProcessorSource(report),
            std::make_unique<qi::snapshot::NativeProcessOpener>(),
            qi::snapshot::NativeAccountLookup(), std::make_unique<qi::ui::Win32GuiResources>(),
            std::make_unique<qi::snapshot::NativeServiceList>()),
        std::make_unique<qi::snapshot::SystemSnapshotter>(
            qi::snapshot::ChooseProcessorSource(report), qi::snapshot::ChooseSystemIoSource(report),
            std::make_unique<qi::snapshot::NativeDiskSource>(log),
            std::make_unique<qi::snapshot::NativeAdapterSource>(log)));
  }
};

// This run's user and elevation; what cannot be read is logged and takes its default: no row is the
// program's own, and the run counts as unelevated.
[[nodiscard]] qi::ui::AppFacts ReadFacts(qi::LogSink& log) {
  qi::ui::AppFacts facts;
  if (const auto user = qi::native::ProcessHandle::Current().User()) {
    facts.own_sid = user->text;
  } else {
    log.Write(qi::LogLevel::kWarn, L"qinternals", L"own user: " + user.error().ToString());
  }
  if (const auto elevation = qi::native::QueryElevation()) {
    facts.elevated = elevation->elevated;
  } else {
    log.Write(qi::LogLevel::kWarn, L"qinternals", L"elevation: " + elevation.error().ToString());
  }
  return facts;
}

// What an elevated restart passes on of `arguments`: all but the event of this run's own start.
[[nodiscard]] std::vector<std::wstring> RestartArguments(
    std::span<const std::wstring_view> arguments) {
  std::vector<std::wstring> kept;
  bool name = false;  // The next one is the event's name.
  for (const std::wstring_view argument : arguments) {
    const bool skipped = std::exchange(name, argument == qi::log::kRestartEventOption);
    if (!skipped && !name) {
      kept.emplace_back(argument);
    }
  }
  return kept;
}

}  // namespace

int RunProgram(std::span<const std::wstring_view> arguments, int show,
               const std::function<void()>& starting) {
  const auto command_line = qi::log::ParseCommandLine(arguments, qi::log::Program::kQinternals);
  if (!command_line) {
    // A GUI program has a stderr only when its parent redirected one.
    for (std::wstring& line : qi::startup::UsageLines(command_line.error())) {
      static_cast<void>(qi::native::WriteStandardLine(
          qi::native::StandardStream::kError, std::move(line), qi::native::LineKind::kText));
    }
    return qi::log::kUsageExitCode;
  }

  qi::log::Log log({.debug_level = command_line->debug_level});
  qi::workers::Workers workers({}, log);
  static_cast<void>(workers.DedicatedUntilRelease(
      L"log", [&log](const std::stop_token& stop) { log.RunWriter(stop); }));
  // Registered first, so it runs last in step 5.
  workers.AddShutdownStep(qi::workers::Phase::kRelease, L"log", [&log] { log.Close(); });
  const qi::Result<bool> elevated = qi::native::QueryElevation().transform(
      [](const qi::native::Elevation& elevation) { return elevation.elevated; });
  // Before anything here uses COM; until the threads below have ended.
  const wil::unique_mta_usage_cookie com = qi::ui::RestrictCom(elevated, log);
  qi::ui::Win32Dispatcher dispatcher(log);
  workers.AddShutdownStep(qi::workers::Phase::kStopNew, L"dispatcher",
                          [&dispatcher] { dispatcher.Close(); });
  const auto launcher = qi::ui::MakeLauncher(elevated);
  qi::ui::Win32ColorChooser colors;
  std::shared_ptr<StartedGui> gui;
  std::unique_ptr<qi::ui::App> app;
  // Step 1 also stops the controllers, when the window did not.
  workers.AddShutdownStep(qi::workers::Phase::kStopNew, L"controllers", [&app] {
    if (app) {
      app->Stop();
    }
  });
  // The debug watchdog of the UI thread, under -d debug or finer.
  std::optional<qi::workers::DispatchWatchdog> watchdog;
  if (command_line->debug_level && *command_line->debug_level >= qi::LogLevel::kDebug) {
    watchdog.emplace(workers, dispatcher, log, qi::native::CurrentThreadId());
  }

  // UI thread only: whether the main window opened, and why `open` failed.
  bool opened = false;
  std::wstring open_failure = L"the start-up did not finish";
  // The window opens on the UI thread once start-up has run on a worker.
  const auto open = [&](std::shared_ptr<StartedGui> started) {
    // Without a window nothing else ends the message loop: a throw on the way there does.
    auto quit = wil::scope_exit([]() noexcept { PostQuitMessage(0); });
    gui = std::move(started);
    const qi::services::ShellContext context{.workers = &workers,
                                             .dispatcher = &dispatcher,
                                             .log = &log,
                                             .launcher = launcher,
                                             .location = gui->started.location.get(),
                                             .store = gui->started.store.get(),
                                             .unusable_folder = gui->started.unusable_folder,
                                             .folder_error = gui->started.folder_error,
                                             .symbols = &gui->symbols->info(),
                                             .downloader = gui->downloader.get(),
                                             .engine = gui->symbols.get(),
                                             .program = L"qinternals",
                                             .probe_report = gui->probe_report,
                                             .arguments = RestartArguments(arguments)};
    app = std::make_unique<qi::ui::App>(
        dispatcher, workers, qi::services::MakeShellServices(context, gui->started.settings),
        qi::ui::AppServices{.processes = qi::services::MakeAmbientProcessService(
                                *gui->ambient, workers, dispatcher),
                            .handles = std::move(gui->handles),
                            .modules = std::move(gui->modules),
                            .dot_net = std::move(gui->dot_net),
                            .files = std::move(gui->files),
                            .network = std::move(gui->network),
                            .counters = std::move(gui->counters),
                            .disk_counters = std::move(gui->disk_counters)},
        colors, std::move(gui->ui), std::move(gui->facts),
        [&workers](qi::workers::Trigger trigger) { workers.Shutdown(trigger); });
    if (!app->Open(show)) {
      open_failure = L"the main window was not created";
      log.Write(qi::LogLevel::kError, L"qinternals", open_failure);
      return;
    }
    opened = true;
    quit.release();
    gui->ambient->Start(app->processes().state().interval);
    // The first rows now, not one interval after the window.
    app->processes().RefreshNow();
    if (!command_line->restart_event.empty()) {
      // The instance that started this one closes once it is told that this window shows. An event
      // that is gone or not this user's is logged and changes nothing here.
      static_cast<void>(workers.Submit(
          qi::workers::Pool::kIo, L"restart event",
          [&log, name = command_line->restart_event](const std::stop_token& /*stop*/) {
            if (const qi::Result<void> told = qi::native::SignalRestart(name); !told) {
              log.Write(qi::LogLevel::kInfo, L"qinternals",
                        L"restart event not set: " + told.error().ToString());
            }
          }));
    }
  };
  const auto start = [&](const std::stop_token& /*stop*/) {
    // A failed start-up still ends the message loop.
    auto quit = wil::scope_exit([&dispatcher]() noexcept {
      try {
        dispatcher.Post(L"quit", [] { PostQuitMessage(0); });
      } catch (...) {
        return;  // Out of memory: no window opens, and nothing ends the loop.
      }
    });
    auto started = std::make_shared<StartedGui>();
    started->debug_privilege = qi::startup::EnableDebugPrivilege(log, L"qinternals");
    if (starting) {
      starting();
    }
    started->started =
        qi::startup::Start(*command_line, log, L"qinternals", qi::startup::LogFileSetting::kFollow);
    // Real-time sessions an instance that ended without its shutdown left running.
    qi::etw::CleanStale(log);
    // Options > Symbols' choice; with no server, no symbol request leaves the computer.
    const qi::services::SymbolChoice symbols =
        qi::services::SymbolChoiceOf(started->started.settings, started->started.location.get());
    const qi::enrich::SymbolServerConfig symbol_config{
        .server = symbols.server,
        .cache = symbols.cache,
        .chosen =
            symbols.cache != qi::services::DefaultSymbolCache(started->started.location.get())};
    started->downloader = std::make_unique<qi::enrich::SymbolDownloader>(
        workers, log, qi::enrich::MakeHttpsTransport(), symbol_config);
    started->downloader->RemoveLeftovers(symbol_config);
    started->symbols = qi::enrich::MakeProgramSymbolEngine(qi::native::HelperProgram::kWindows,
                                                           workers, log, started->downloader.get());
    qi::native::ProbeReport report = qi::native::RunProbes();
    started->ui = qi::ui::ProbeUi(report.build);
    report.results.push_back(started->ui.result);
    started->facts = ReadFacts(log);
    // A copy: the searches' process list choices note the same source again, which the report holds
    // once.
    qi::native::ProbeReport search_report = report;
    started->handles = qi::services::MakeHandleService(
        {.workers = &workers, .dispatcher = &dispatcher, .log = &log, .report = &search_report});
    const auto reads = std::make_shared<qi::workers::BoundedProcessReads>(
        workers.Terminable(L"process-reads", qi::workers::BoundedProcessReads::kDeadline));
    started->enricher = std::make_unique<qi::enrich::Enricher>(
        workers, std::make_shared<qi::enrich::SystemFiles>(reads));
    started->modules = qi::services::MakeModuleService({.workers = &workers,
                                                        .dispatcher = &dispatcher,
                                                        .log = &log,
                                                        .report = &search_report,
                                                        .enricher = started->enricher.get(),
                                                        .reads = reads});
    started->files = qi::services::MakeFileFactsService(*started->enricher, workers, dispatcher);
    // Its own copy: its process list choice notes its source in it once more.
    qi::native::ProbeReport network_report = report;
    started->network = qi::services::MakeNetworkService(
        {.workers = &workers, .dispatcher = &dispatcher, .log = &log, .report = &network_report});
    const qi::services::CountersContext counters{
        .workers = &workers, .dispatcher = &dispatcher, .log = &log};
    started->counters = qi::services::MakeNetworkCountersService(counters);
    started->disk_counters = qi::services::MakeDiskCountersService(counters);
    started->dot_net = qi::services::MakeDotNetService(
        qi::snapshot::MakeDotNetDetector(report, reads), workers, dispatcher);
    started->MakeAmbient(report, workers, log);
    started->probe_report = qi::native::FormatProbeReport(report);
    quit.release();
    dispatcher.Post(L"open", [&open, &open_failure, started] {
      try {
        open(started);
      } catch (...) {
        open_failure = qi::CurrentExceptionText();
        throw;  // The dispatcher logs it.
      }
    });
  };
  const qi::workers::OperationHandle startup =
      workers.Submit(qi::workers::Pool::kIo, L"startup", start);

  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    if (app && app->PreTranslate(message)) {
      continue;
    }
    static_cast<void>(TranslateMessage(&message));
    static_cast<void>(DispatchMessageW(&message));
  }
  workers.Shutdown(app ? app->trigger() : qi::workers::Trigger::kRunEnd);
  if (opened) {
    return kExitOk;
  }
  // The task wrapper logged the start-up's failure; the shutdown has joined its thread.
  const std::wstring reason = startup.failure().value_or(open_failure);
  static_cast<void>(qi::native::WriteStandardLine(qi::native::StandardStream::kError,
                                                  L"qinternals: no window opened: " + reason,
                                                  qi::native::LineKind::kText));
  return kExitNoWindow;
}
