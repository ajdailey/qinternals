#pragma once

#include <optional>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/folders.h"

namespace qi::log {

// The capture statistics Save Diagnostics includes: event, drop and discard counts. Counts only,
// never captured event data.
class CaptureStatistics {
 public:
  CaptureStatistics(const CaptureStatistics&) = delete;
  CaptureStatistics& operator=(const CaptureStatistics&) = delete;
  CaptureStatistics(CaptureStatistics&&) = delete;
  CaptureStatistics& operator=(CaptureStatistics&&) = delete;
  virtual ~CaptureStatistics() = default;

  [[nodiscard]] virtual std::wstring Text() const = 0;

 protected:
  CaptureStatistics() = default;
};

// The statistics of a program with no capture.
class NoCaptureStatistics final : public CaptureStatistics {
 public:
  [[nodiscard]] std::wstring Text() const override { return L"no capture\r\n"; }
};

struct DiagnosticsInput {
  // The debug log file's name in <settings folder>\logs, which WriteDiagnostics holds while it
  // reads. Call Log::WaitWritten first, so the file holds the queued lines.
  std::optional<std::wstring> log_file_name{};
  std::vector<std::wstring> recent_lines{};  // Used when no file is attached.
  // A file name in the settings folder (qinternals.conf); a missing file is left out.
  std::optional<std::wstring> settings_file_name{};
  // Keys of that file whose value the bundle withholds: a line with a value reads <key>=<set>, an
  // empty one is left out.
  std::vector<std::wstring> withheld_keys{};
  std::wstring windows{};       // The About runtime facts.
  std::wstring probe_report{};  // native::FormatProbeReport.
};

// Bytes of the debug log file a bundle holds: its end, when a failed roll let it grow.
inline constexpr std::uint64_t kBundleLogBytes = 16ULL * 1024 * 1024;

// Writes qinternals-diagnostics-<yyyyMMdd-HHmmss>-<pid>.zip in `settings_folder`, held by the
// caller (settings::SettingsLocation::Hold), through a temporary file and a replace, and returns
// its path. The logs folder is held for the log read; reads refuse a link (native::ReadFileCapped).
// Entries: log.txt (the debug log file's last kBundleLogBytes, or the recent lines),
// qinternals.conf with the withheld keys' values replaced, windows.txt, probes.txt and
// capture-statistics.txt, stored without compression. A part that cannot be read becomes an entry
// holding the error. Blocks: call it from a worker.
[[nodiscard]] Result<std::wstring> WriteDiagnostics(const native::HeldDirectory& settings_folder,
                                                    const DiagnosticsInput& input,
                                                    const CaptureStatistics& statistics);

}  // namespace qi::log
