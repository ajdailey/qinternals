#pragma once

#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "qi/services/about_service.h"
#include "qi/services/file_service.h"
#include "qi/services/launcher.h"
#include "qi/services/log_service.h"
#include "qi/services/restart_service.h"
#include "qi/services/settings_service.h"
#include "qi/services/symbol_service.h"

namespace qi::workers {
class Dispatcher;
class Workers;
}  // namespace qi::workers

namespace qi::log {
class Log;
}  // namespace qi::log

namespace qi::enrich {
class SymbolDownloader;
class SymbolEngine;
}  // namespace qi::enrich

namespace qi::native {
struct SymbolEngineInfo;
}  // namespace qi::native

namespace qi::settings {
class Settings;
class SettingsLocation;
class SettingsStore;
}  // namespace qi::settings

namespace qi::services {

// What the shell services use. Each raw pointer outlives the services and Workers' shutdown join: a
// queued task uses them.
struct ShellContext {
  workers::Workers* workers = nullptr;
  workers::Dispatcher* dispatcher = nullptr;
  log::Log* log = nullptr;
  // Shared: a restart's thread, held by the administrator prompt, can outlive the program's
  // objects.
  std::shared_ptr<Launcher> launcher{};
  // Both null without a settings folder: saving is skipped, and the debug log file, Open Log
  // Folder and Save Diagnostics fail with ERROR_PATH_NOT_FOUND.
  const settings::SettingsLocation* location = nullptr;
  settings::SettingsStore* store = nullptr;
  // startup::Started's two: why both are null, told once through WatchSaves.
  std::wstring unusable_folder{};
  std::optional<Error> folder_error{};
  // For About and Save Diagnostics; null: no symbol engine was made.
  const native::SymbolEngineInfo* symbols = nullptr;
  // For Options > Symbols; null: Test fails, and a choice is only saved.
  enrich::SymbolDownloader* downloader = nullptr;
  enrich::SymbolEngine* engine = nullptr;
  std::wstring program;       // The debug log file is <program>.log.
  std::wstring probe_report;  // The diagnostics bundle's probes.txt.
  // What an elevated restart passes on: this run's arguments, without --restart-event.
  std::vector<std::wstring> arguments{};
  std::chrono::milliseconds restart_bound = kRestartBound;  // Shorter in a test.
};

struct ShellServices {
  std::unique_ptr<SettingsService> settings;
  std::unique_ptr<LogService> log;
  std::unique_ptr<AboutService> about;
  std::unique_ptr<RestartService> restart;
  std::unique_ptr<FileService> files;
  std::unique_ptr<SymbolService> symbols;
};

// The shell services over `context`, from `initial`, the settings loaded at start. The log
// service installs the log's warning listener and removes it when destroyed.
[[nodiscard]] ShellServices MakeShellServices(const ShellContext& context,
                                              const settings::Settings& initial);

}  // namespace qi::services
