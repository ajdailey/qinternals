#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "qi/log/command_line.h"
#include "qi/log/log.h"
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

// Start with the location given, for tests.
[[nodiscard]] Started Start(const log::CommandLine& command_line, log::Log& log,
                            std::wstring_view program, LogFileSetting setting,
                            std::unique_ptr<settings::SettingsLocation> location);

}  // namespace qi::startup
