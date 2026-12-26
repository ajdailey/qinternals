#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"

namespace qi::settings {

// Sleeps for `time`.
void Pause(std::chrono::milliseconds time);

// What a SettingsStore writes and waits with; a test gives its own.
struct StoreParts {
  // Writes the file `name` in `folder`, whole or not at all.
  std::function<Result<void>(const native::HeldDirectory& folder, std::wstring_view name,
                             std::span<const std::byte> bytes)>
      write = [](const native::HeldDirectory& folder, std::wstring_view name,
                 std::span<const std::byte> bytes) {
        return native::WriteFileReplacing(folder, name, bytes);
      };
  std::function<std::chrono::steady_clock::time_point()> now = [] {
    return std::chrono::steady_clock::now();
  };
  std::function<void(std::chrono::milliseconds)> pause = &Pause;
};

// Loads and saves qinternals.conf in a SettingsLocation. Both block: call them from a worker, one
// call at a time. The location and the log outlive the store. Each call holds the folder
// (SettingsLocation::Hold) while it uses names in it; reads refuse a link (native::ReadFileCapped).
//
// Load returns defaults when the file is missing or cannot be used:
// - Malformed or over kSettingsFileCap: one WARN; the first Save copies the file to
//   qinternals.conf.invalid before writing. A copy that fails, but for a file in use, disables
//   saving with one ERROR, so the file is never lost.
// - Written by a later version (`version` above 1), a read error (access, a link, a file still in
//   use after about 250 ms), or a settings folder Hold refuses (a junction, the executable's
//   folder): one WARN and saving disabled for the run; the file is never overwritten.
// A Save whose folder Hold refuses, or cannot create, or whose write is refused for access (a
// folder, file or medium this user cannot write) disables saving with one WARN. Once disabled, Save
// fails without logging. Any other failure, such as a file another program has open
// (ERROR_SHARING_VIOLATION) or a full disk, leaves saving enabled: one WARN for the failures up to
// the next save that succeeds. A folder missing at Load leaves saving enabled; the first Save
// creates it.
class SettingsStore {
 public:
  SettingsStore(const SettingsLocation& location, LogSink& log, StoreParts parts = {});

  // Defaults when the file is missing or cannot be used. Waits up to about 250 ms for another
  // program to close the file.
  [[nodiscard]] Settings Load();
  // Writes through a temporary file and a replace (native::WriteFileReplacing). Settings that are
  // too many for a file are saved without some, first those this version does not read, with one
  // WARN.
  [[nodiscard]] Result<void> Save(const Settings& settings);
  // One Save of `settings`, for a thread that can outlive the store, the location and the log: it
  // uses none of them, logs to the sink it is given, and changes nothing here. Between two calls.
  [[nodiscard]] std::move_only_function<Result<void>(LogSink& log)> DetachedSave(
      Settings settings) const;

  [[nodiscard]] bool saving_disabled() const noexcept { return disabled_.has_value(); }
  // Why; none while saving is enabled.
  [[nodiscard]] const std::optional<Error>& disabled() const noexcept { return disabled_; }

 private:
  // The file's bytes, read again while another program has it open.
  [[nodiscard]] Result<std::vector<std::byte>> ReadSettingsFile(
      const native::HeldDirectory& folder) const;
  void Log(LogLevel level, const std::wstring& message) const noexcept;
  void Disable(const Error& error, const std::wstring& message);
  // A failed save that leaves saving enabled: one WARN until a save succeeds. Returns the error.
  [[nodiscard]] Result<void> NotSaved(const Error& error);

  const SettingsLocation* location_;
  LogSink* log_;
  StoreParts parts_;
  bool quarantine_ = false;  // Copy the file to .invalid before the first save.
  bool left_out_ = false;    // A save left keys out for want of room.
  bool failing_ = false;     // The last save failed, with saving enabled.
  std::optional<Error> disabled_;
};

}  // namespace qi::settings
