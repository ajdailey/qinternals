#pragma once

#include <optional>
#include <string>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"

namespace qi::settings {

// Loads and saves qinternals.conf in a SettingsLocation. Both block: call them from a worker, one
// call at a time. The location and the log outlive the store. Each call holds the folder
// (SettingsLocation::Hold) while it uses names in it; reads refuse a link (native::ReadFileCapped).
//
// Load returns defaults when the file is missing or cannot be used:
// - Malformed or over kSettingsFileCap: one WARN; the first Save copies the file to
//   qinternals.conf.invalid before writing. A copy that fails disables saving with one ERROR, so
//   the file is never lost.
// - Written by a later version (`version` above 1), a read error (sharing, access, a link), or a
//   settings folder Hold refuses (a junction, the executable's folder): one WARN and saving
//   disabled for the run; the file is never overwritten.
// A Save whose folder Hold fails (refused, or missing and not creatable) or whose write is refused
// for access (a read-only folder or medium) disables saving with one WARN. Once disabled, Save
// fails without logging. A folder missing at Load leaves saving enabled; the first Save creates
// it.
class SettingsStore {
 public:
  SettingsStore(const SettingsLocation& location, LogSink& log) noexcept;

  // Defaults when the file is missing or cannot be used.
  [[nodiscard]] Settings Load();
  // Writes through a temporary file and a replace (native::WriteFileReplacing).
  [[nodiscard]] Result<void> Save(const Settings& settings);

  [[nodiscard]] bool saving_disabled() const noexcept { return disabled_.has_value(); }

 private:
  void Log(LogLevel level, const std::wstring& message) const noexcept;
  void Disable(const Error& error, const std::wstring& message);

  const SettingsLocation* location_;
  LogSink* log_;
  bool quarantine_ = false;  // Copy the file to .invalid before the first save.
  std::optional<Error> disabled_;
};

}  // namespace qi::settings
