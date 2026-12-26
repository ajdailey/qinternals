#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "capture_run.h"
#include "console_lines.h"
#include "qi/cli/handles_command.h"
#include "qi/cli/handles_output.h"
#include "qi/cli/modules_command.h"
#include "qi/cli/modules_output.h"
#include "qi/cli/network_command.h"
#include "qi/cli/network_output.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_source.h"
#include "qi/enrich/symbol_engine.h"
#include "qi/etw/clean_stale.h"
#include "qi/log/command_line.h"
#include "qi/log/log.h"
#include "qi/native/console_control.h"
#include "qi/native/console_output.h"
#include "qi/native/loader_rules.h"
#include "qi/native/probes.h"
#include "qi/native/scoped_privilege.h"
#include "qi/services/handle_service.h"
#include "qi/services/module_service.h"
#include "qi/services/network_service.h"
#include "qi/startup/about.h"
#include "qi/startup/startup.h"
#include "qi/startup/usage.h"
#include "qi/workers/console_dispatcher.h"
#include "qi/workers/process_reads.h"
#include "qi/workers/workers.h"

namespace {

using qi::app::kComponent;
using qi::app::kExitFailure;
using qi::app::kExitOk;
using qi::app::kStringMissing;
using qi::app::WriteLine;
using qi::native::StandardStream;

// Prints the refusal, if any, and the usage line to stderr; the exit code.
[[nodiscard]] int Usage(const std::optional<qi::log::UsageError>& error) {
  for (std::wstring& line : qi::startup::UsageLines(error)) {
    // The usage line is the outcome; a failed write to stderr does not change the exit code.
    static_cast<void>(WriteLine(StandardStream::kError, std::move(line)));
  }
  return qi::log::kUsageExitCode;
}

// The About lines, or the text of the failure to read their strings.
using AboutText = std::expected<std::vector<std::wstring>, std::wstring>;

[[nodiscard]] AboutText ReadAbout(const qi::startup::Started& started,
                                  const qi::native::SymbolEngineInfo& symbols) {
  const qi::Result<qi::startup::AboutStrings> strings = qi::startup::LoadAboutStrings();
  if (!strings) {
    return std::unexpected(std::wstring(kStringMissing) + strings.error().ToString());
  }
  return qi::startup::FormatAbout(qi::startup::QueryAboutInfo(started.location.get(), &symbols),
                                  *strings);
}

// Runs qi --version: the start-up and the About facts on a worker, printed here.
[[nodiscard]] int Version(const qi::log::CommandLine& command_line, qi::log::Log& log,
                          qi::workers::Workers& workers, qi::workers::ConsoleDispatcher& dispatcher,
                          qi::enrich::EarlySession& session) {
  std::optional<AboutText> about;
  static_cast<void>(workers.Submit(
      qi::workers::Pool::kIo, L"startup",
      [&command_line, &log, &workers, &dispatcher, &session,
       &about](const std::stop_token& /*stop*/) {
        // Posted last, also when the task throws: Run returns once the result is applied.
        const auto close = wil::scope_exit([&dispatcher]() noexcept {
          try {
            dispatcher.Post(L"close", [&dispatcher] { dispatcher.Close(); });
          } catch (...) {
            dispatcher.Close();  // Out of memory: the result, if posted, is dropped.
          }
        });
        const qi::startup::Started started =
            qi::startup::Start(command_line, log, L"qi", qi::startup::LogFileSetting::kIgnore);
        qi::etw::CleanStale(log);
        const std::unique_ptr<qi::enrich::SymbolEngine> symbols =
            qi::enrich::MakeProgramSymbolEngine(std::move(session), workers, log);
        dispatcher.Post(L"about", [&about, text = ReadAbout(started, symbols->info())]() mutable {
          about = std::move(text);
        });
      }));
  // Returns once the task's result is applied, or when a console event's shutdown closes the
  // dispatcher.
  dispatcher.Run();
  if (!about) {
    return kExitFailure;
  }
  if (!*about) {
    static_cast<void>(WriteLine(StandardStream::kError, about->error()));
    return kExitFailure;
  }
  for (const std::wstring& line : **about) {
    if (!WriteLine(StandardStream::kOutput, line)) {
      return kExitFailure;
    }
  }
  return kExitOk;
}

// What qi handles keeps until the workers' join: the services' queued tasks use it.
struct HandlesRun {
  std::optional<qi::native::ScopedPrivilege> debug_privilege;
  qi::native::ProbeReport report;
  std::unique_ptr<qi::services::HandleService> service;
  std::optional<qi::cli::HandlesCommand> command;
};

// Runs qi handles: the start-up, SeDebugPrivilege, the probes and the service on a worker, then the
// search on this thread until it ends or a console event's shutdown closes the dispatcher.
[[nodiscard]] int Handles(const qi::log::CommandLine& command_line, qi::log::Log& log,
                          qi::workers::Workers& workers, qi::workers::ConsoleDispatcher& dispatcher,
                          HandlesRun& run) {
  static_cast<void>(workers.Submit(
      qi::workers::Pool::kIo, L"handles startup",
      [&command_line, &log, &workers, &dispatcher, &run](const std::stop_token& /*stop*/) {
        bool started = false;
        // Without a started search nothing else closes the dispatcher: a failure or a throw does.
        const auto close = wil::scope_exit([&dispatcher, &started]() noexcept {
          if (!started) {
            try {
              dispatcher.Post(L"close", [&dispatcher] { dispatcher.Close(); });
            } catch (...) {
              dispatcher.Close();
            }
          }
        });
        static_cast<void>(
            qi::startup::Start(command_line, log, L"qi", qi::startup::LogFileSetting::kIgnore));
        qi::etw::CleanStale(log);
        qi::Result<qi::cli::HandleTexts> texts = qi::cli::LoadHandleTexts();
        if (!texts) {
          static_cast<void>(WriteLine(StandardStream::kError,
                                      std::wstring(kStringMissing) + texts.error().ToString()));
          return;
        }
        run.debug_privilege = qi::startup::EnableDebugPrivilege(log, kComponent);
        run.report = qi::native::RunProbes();
        std::unique_ptr<qi::services::HandleService> service = qi::services::MakeHandleService(
            {.workers = &workers, .dispatcher = &dispatcher, .log = &log, .report = &run.report});
        dispatcher.Post(
            L"handles start", [&command_line, &dispatcher, &run, service = std::move(service),
                               words = *std::move(texts)]() mutable {
              run.service = std::move(service);
              const auto write = [](StandardStream stream) {
                return [stream](std::wstring line) { return WriteLine(stream, std::move(line)); };
              };
              run.command.emplace(*command_line.handles, std::move(words),
                                  write(StandardStream::kOutput), write(StandardStream::kError));
              run.command->Start(*run.service, [&dispatcher] { dispatcher.Close(); });
            });
        started = true;
      }));
  dispatcher.Run();
  if (!run.command) {
    return kExitFailure;
  }
  // Also after Ctrl+C: the controller stops on this thread, its own.
  run.command->Finish();
  return run.command->exit_code();
}

// What qi modules keeps until the workers' join, as HandlesRun.
struct ModulesRun {
  std::optional<qi::native::ScopedPrivilege> debug_privilege;
  qi::native::ProbeReport report;
  std::unique_ptr<qi::enrich::Enricher> enricher;  // Before `service`, which uses it.
  std::unique_ptr<qi::services::ModuleService> service;
  std::optional<qi::cli::ModulesCommand> command;
};

// Runs qi modules as Handles runs qi handles.
[[nodiscard]] int Modules(const qi::log::CommandLine& command_line, qi::log::Log& log,
                          qi::workers::Workers& workers, qi::workers::ConsoleDispatcher& dispatcher,
                          ModulesRun& run) {
  static_cast<void>(workers.Submit(
      qi::workers::Pool::kIo, L"modules startup",
      [&command_line, &log, &workers, &dispatcher, &run](const std::stop_token& /*stop*/) {
        bool started = false;
        const auto close = wil::scope_exit([&dispatcher, &started]() noexcept {
          if (!started) {
            try {
              dispatcher.Post(L"close", [&dispatcher] { dispatcher.Close(); });
            } catch (...) {
              dispatcher.Close();
            }
          }
        });
        static_cast<void>(
            qi::startup::Start(command_line, log, L"qi", qi::startup::LogFileSetting::kIgnore));
        qi::etw::CleanStale(log);
        qi::Result<qi::cli::ModuleTexts> texts = qi::cli::LoadModuleTexts();
        if (!texts) {
          static_cast<void>(WriteLine(StandardStream::kError,
                                      std::wstring(kStringMissing) + texts.error().ToString()));
          return;
        }
        run.debug_privilege = qi::startup::EnableDebugPrivilege(log, kComponent);
        run.report = qi::native::RunProbes();
        const auto reads = std::make_shared<qi::workers::BoundedProcessReads>(
            workers.Terminable(L"process-reads", qi::workers::BoundedProcessReads::kDeadline));
        run.enricher = std::make_unique<qi::enrich::Enricher>(
            workers, std::make_shared<qi::enrich::SystemFiles>(reads));
        std::unique_ptr<qi::services::ModuleService> service =
            qi::services::MakeModuleService({.workers = &workers,
                                             .dispatcher = &dispatcher,
                                             .log = &log,
                                             .report = &run.report,
                                             .enricher = run.enricher.get(),
                                             .reads = reads});
        dispatcher.Post(
            L"modules start", [&command_line, &dispatcher, &run, service = std::move(service),
                               words = *std::move(texts)]() mutable {
              run.service = std::move(service);
              const auto write = [](StandardStream stream) {
                return [stream](std::wstring line) { return WriteLine(stream, std::move(line)); };
              };
              run.command.emplace(*command_line.modules, std::move(words),
                                  write(StandardStream::kOutput), write(StandardStream::kError));
              run.command->Start(*run.service, [&dispatcher] { dispatcher.Close(); });
            });
        started = true;
      }));
  dispatcher.Run();
  if (!run.command) {
    return kExitFailure;
  }
  run.command->Finish();
  return run.command->exit_code();
}

// What qi network keeps until the workers' join, as HandlesRun.
struct NetworkRun {
  std::optional<qi::native::ScopedPrivilege> debug_privilege;
  qi::native::ProbeReport report;
  std::unique_ptr<qi::services::NetworkService> service;
  std::optional<qi::cli::NetworkCommand> command;
};

// Runs qi network as Handles runs qi handles. SeDebugPrivilege lets the owner lookups and the
// process list read other accounts' processes.
[[nodiscard]] int Network(const qi::log::CommandLine& command_line, qi::log::Log& log,
                          qi::workers::Workers& workers, qi::workers::ConsoleDispatcher& dispatcher,
                          NetworkRun& run) {
  static_cast<void>(workers.Submit(
      qi::workers::Pool::kIo, L"network startup",
      [&command_line, &log, &workers, &dispatcher, &run](const std::stop_token& /*stop*/) {
        bool started = false;
        const auto close = wil::scope_exit([&dispatcher, &started]() noexcept {
          if (!started) {
            try {
              dispatcher.Post(L"close", [&dispatcher] { dispatcher.Close(); });
            } catch (...) {
              dispatcher.Close();
            }
          }
        });
        static_cast<void>(
            qi::startup::Start(command_line, log, L"qi", qi::startup::LogFileSetting::kIgnore));
        qi::etw::CleanStale(log);
        qi::Result<qi::cli::NetworkTexts> texts = qi::cli::LoadNetworkTexts();
        if (!texts) {
          static_cast<void>(WriteLine(StandardStream::kError,
                                      std::wstring(kStringMissing) + texts.error().ToString()));
          return;
        }
        run.debug_privilege = qi::startup::EnableDebugPrivilege(log, kComponent);
        run.report = qi::native::RunProbes();
        std::unique_ptr<qi::services::NetworkService> service = qi::services::MakeNetworkService(
            {.workers = &workers, .dispatcher = &dispatcher, .log = &log, .report = &run.report});
        dispatcher.Post(
            L"network start", [&command_line, &dispatcher, &run, service = std::move(service),
                               words = *std::move(texts)]() mutable {
              run.service = std::move(service);
              const auto write = [](StandardStream stream) {
                return [stream](std::wstring line) { return WriteLine(stream, std::move(line)); };
              };
              run.command.emplace(*command_line.network, std::move(words),
                                  write(StandardStream::kOutput), write(StandardStream::kError));
              run.command->Start(*run.service, [&dispatcher] { dispatcher.Close(); });
            });
        started = true;
      }));
  dispatcher.Run();
  if (!run.command) {
    return kExitFailure;
  }
  run.command->Finish();
  return run.command->exit_code();
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (const qi::Result<void> rules = qi::native::ApplyLoaderRules(); !rules) {
    static_cast<void>(WriteLine(StandardStream::kError, L"qi: " + rules.error().ToString()));
    return kExitFailure;
  }
  const std::span<wchar_t*> all(argv, static_cast<std::size_t>(argc));
  std::vector<std::wstring_view> arguments;
  for (const wchar_t* argument : all.subspan(all.empty() ? 0 : 1)) {
    arguments.emplace_back(argument);
  }
  const auto command_line = qi::log::ParseCommandLine(arguments, qi::log::Program::kQi);
  if (!command_line) {
    return Usage(command_line.error());
  }
  if (!command_line->version && !command_line->handles && !command_line->modules &&
      !command_line->network && !command_line->capture) {
    return Usage(std::nullopt);
  }
  // Before any thread starts, for the one command that makes a symbol engine. The others never use
  // `session`.
  qi::enrich::EarlySession session =
      command_line->version ? qi::enrich::OpenEarlySession() : qi::enrich::FeedbackOff{};

  qi::log::Log log({.debug_level = command_line->debug_level, .to_stderr = true});
  qi::workers::Workers workers({}, log);
  static_cast<void>(workers.DedicatedUntilRelease(
      L"log", [&log](const std::stop_token& stop) { log.RunWriter(stop); }));
  // Registered first, so it runs last in step 5.
  workers.AddShutdownStep(qi::workers::Phase::kRelease, L"log", [&log] { log.Close(); });
  qi::workers::ConsoleDispatcher dispatcher;
  workers.AddShutdownStep(qi::workers::Phase::kStopNew, L"dispatcher",
                          [&dispatcher] { dispatcher.Close(); });
  qi::app::CaptureRun capture;
  // A console event runs the shutdown on the system's handler thread; the end-of-run call below
  // then waits for it to finish. The first Ctrl+C of qi capture only ends the recording.
  const qi::Result<qi::native::ConsoleControlHandler> console =
      qi::native::ConsoleControlHandler::Install([&](qi::native::ConsoleEvent event) {
        try {
          if (command_line->capture && capture.TakeEvent(event, dispatcher)) {
            return;
          }
          workers.Shutdown(qi::workers::TriggerFor(event));
        } catch (...) {
          log.Write(qi::LogLevel::kError, kComponent,
                    std::format(L"console control handler: the shutdown threw: {}",
                                qi::CurrentExceptionText()));
        }
      });
  int exit_code = kExitFailure;
  HandlesRun handles;
  ModulesRun modules;
  NetworkRun network;
  if (console && command_line->handles) {
    exit_code = Handles(*command_line, log, workers, dispatcher, handles);
  } else if (console && command_line->modules) {
    exit_code = Modules(*command_line, log, workers, dispatcher, modules);
  } else if (console && command_line->network) {
    exit_code = Network(*command_line, log, workers, dispatcher, network);
  } else if (console && command_line->capture) {
    exit_code = qi::app::Capture(*command_line, log, workers, dispatcher, capture);
  } else if (console) {
    exit_code = Version(*command_line, log, workers, dispatcher, session);
  } else {
    log.Write(qi::LogLevel::kError, kComponent, console.error().ToString());
  }
  workers.Shutdown(qi::workers::Trigger::kRunEnd);
  return exit_code;
}
