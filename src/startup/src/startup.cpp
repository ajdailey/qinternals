#include "qi/startup/startup.h"

#include <format>
#include <utility>

#include "qi/common/version.h"
#include "qi/native/folders.h"
#include "qi/native/system_info.h"

namespace qi::startup {
namespace {

constexpr std::wstring_view kComponent = L"startup";

}  // namespace

Started Start(const log::CommandLine& command_line, log::Log& log, std::wstring_view program,
              LogFileSetting setting) {
  Result<std::unique_ptr<settings::SettingsLocation>> location = settings::SelectLocation();
  if (!location) {
    log.Write(LogLevel::kError, kComponent,
              std::format(L"no settings folder, defaults apply{}: {}",
                          command_line.log_file ? L" and no debug log file" : L"",
                          location.error().ToString()));
    log.DiscardPending();
    return {};
  }
  return Start(command_line, log, program, setting, *std::move(location));
}

Started Start(const log::CommandLine& command_line, log::Log& log, std::wstring_view program,
              LogFileSetting setting, std::unique_ptr<settings::SettingsLocation> location) {
  Started started;
  started.store = std::make_unique<settings::SettingsStore>(*location, log);
  started.settings = started.store->Load();
  if (command_line.log_file ||
      (setting == LogFileSetting::kFollow && started.settings.log_file())) {
    // Held through the attach; the log then holds its logs folder until the detach.
    if (const Result<native::HeldDirectory> folder = location->Hold(settings::Create::kIfMissing);
        !folder) {
      log.Write(LogLevel::kError, kComponent,
                std::format(L"debug log file not attached: {}", folder.error().ToString()));
    } else if (const Result<std::wstring> file = log.AttachFile(*folder, program)) {
      started.log_file = *file;
    }
  }
  log.DiscardPending();  // No effect once the file attached.
  log.Write(LogLevel::kInfo, kComponent,
            std::format(L"{} {} ({}), process {}, settings {} (portable {})", program, kVersion,
                        kArchitecture, native::CurrentProcessId(), location->folder(),
                        location->portable() ? L"on" : L"off"));
  started.location = std::move(location);
  return started;
}

}  // namespace qi::startup
