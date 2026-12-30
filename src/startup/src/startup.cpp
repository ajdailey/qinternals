#include "qi/startup/startup.h"

#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string_view>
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
  return Start(command_line, log, program, setting, settings::SelectLocation());
}

Started Start(const log::CommandLine& command_line, log::Log& log, std::wstring_view program,
              LogFileSetting setting, settings::LocationChoice selected) {
  if (!selected) {
    log.Write(LogLevel::kError, kComponent,
              std::format(L"no settings folder, defaults apply{}: {}",
                          command_line.log_file ? L" and no debug log file" : L"",
                          selected.error().error.ToString()));
    log.DiscardPending();
    Started none;
    none.unusable_folder = std::move(selected.error().unusable_folder);
    if (!none.unusable_folder.empty() && !selected.error().not_of_user) {
      none.folder_error = std::move(selected.error().error);
    }
    return none;
  }
  std::unique_ptr<settings::SettingsLocation> location = *std::move(selected);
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

std::optional<native::ScopedPrivilege> EnableDebugPrivilege(LogSink& log,
                                                            std::wstring_view component) {
  Result<native::ScopedPrivilege> enabled =
      native::ScopedPrivilege::Enable(native::Privilege::kDebug);
  if (enabled) {
    return *std::move(enabled);
  }
  constexpr std::uint32_t kErrorNotAllAssigned = 1300;  // ERROR_NOT_ALL_ASSIGNED
  const LogLevel level =
      enabled.error().code() == kErrorNotAllAssigned ? LogLevel::kDebug : LogLevel::kWarn;
  if (log.Enabled(level)) {
    log.Write(level, component, L"SeDebugPrivilege not enabled: " + enabled.error().ToString());
  }
  return std::nullopt;
}

}  // namespace qi::startup
