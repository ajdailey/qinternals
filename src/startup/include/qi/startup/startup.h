#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "qi/common/error.h"
#include "qi/common/log_sink.h"
#include "qi/log/command_line.h"
#include "qi/log/log.h"
#include "qi/native/scoped_privilege.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"
#include "qi/settings/store.h"

namespace qi::startup {

// What both programs know once their start-up work is done. `location` and `store` are null when
// no settings folder could be chosen; `settings` then holds the defaults.
struct Started {
  std::unique_ptr<settings::SettingsLocation> location;
  std::unique_ptr<settings::SettingsStore> store;
  settings::Settings settings;
  std::optional<std::wstring> log_file;  // The attached debug log file.
  // The local application data folder when this run, as administrator, does not use it
  // (settings::NoLocation): the reason for the null `location`. Else empty.
  std::wstring unusable_folder;
  // Why that folder could not be opened; none: it is not the user's.
  std::optional<Error> folder_error;
};

// Whether the persisted log.file setting attaches the debug log file. qi.exe attaches it on -l
// only, so a qi run writes nothing unless asked.
enum class LogFileSetting : std::uint8_t { kFollow, kIgnore };

// The start-up both programs share: chooses the settings location, loads qinternals.conf, and
// attaches the debug log file (<logs>\<program>.log) when -l asks for it, or log.file under
// kFollow; otherwise drops the lines the log kept for the file. Logs the program, version and
// settings folder at INFO. Blocks: call it from a worker. `log` outlives the returned store.
[[nodiscard]] Started Start(const log::CommandLine& command_line, log::Log& log,
                            std::wstring_view program, LogFileSetting setting);

// Start with the location given, or the error of the choice, for tests.
[[nodiscard]] Started Start(const log::CommandLine& command_line, log::Log& log,
                            std::wstring_view program, LogFileSetting setting,
                            settings::LocationChoice selected);

// SeDebugPrivilege enabled in the process token for the life of the returned scope, so that an
// elevated run opens the processes whose security descriptor does not admit it; nullopt when the
// token does not hold it (every run that is not elevated; logged at DEBUG under `component`) or
// the enable fails (logged at WARN).
[[nodiscard]] std::optional<native::ScopedPrivilege> EnableDebugPrivilege(
    LogSink& log, std::wstring_view component);

}  // namespace qi::startup
