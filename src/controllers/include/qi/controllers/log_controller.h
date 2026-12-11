#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "qi/common/expected.h"
#include "qi/controllers/controller_base.h"
#include "qi/controllers/notice.h"
#include "qi/services/log_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {

// The log commands of the Help menu and the Show Log window, in their enablement table
// (log_controller.cpp).
enum class LogCommand : std::uint8_t {
  kShowLog,          // Help > Show Log, and the status-bar marker.
  kCopyLog,          // Show Log's Copy.
  kDebugLogFile,     // Help > Debug Log File.
  kOpenLogFolder,    // Help > Open Log Folder.
  kSaveDiagnostics,  // Help > Save Diagnostics.
};
inline constexpr std::size_t kLogCommandCount = 5;

using LogEnablement = Enablement<LogCommand, kLogCommandCount>;

struct LogState {
  bool new_warnings = false;  // A WARN or ERROR line since Show Log last opened: the marker.
  bool log_file = false;      // The debug log file is attached: the menu item's check.
  bool window_open = false;   // The Show Log window is open.
  bool has_lines = false;     // The window shows at least one line.
  std::size_t busy_count = 0;
  std::size_t background_count = 0;
  LogEnablement enablement;

  friend bool operator==(const LogState&, const LogState&) = default;
};

// The log commands' view: the Help menu items, the status-bar marker and the Show Log window.
// Called on the controller thread only.
class LogView {
 public:
  LogView() = default;
  LogView(const LogView&) = delete;
  LogView& operator=(const LogView&) = delete;
  LogView(LogView&&) = delete;
  LogView& operator=(LogView&&) = delete;
  virtual ~LogView() = default;

  virtual void ShowLogState(const LogState& state) = 0;
  // Opens the modeless Show Log window, or brings the open one to the front. The view opens it
  // after the call returns, from its own message.
  virtual void OpenLogWindow() = 0;
  // The lines Show Log shows, oldest first.
  virtual void ShowLogLines(const services::LogLines& lines) = 0;
};

// The log commands' controller: the status-bar marker from the warning watch, Show Log (opening
// it resets the marker and reads the recent lines), Debug Log File, Open Log Folder and Save
// Diagnostics. Their results and failures are notices. Confined to the controller thread;
// `service`, `view` and `notices` outlive it.
class LogController final : public ControllerBase {
 public:
  LogController(services::LogService& service, LogView& view, Notices& notices);
  LogController(const LogController&) = delete;
  LogController& operator=(const LogController&) = delete;
  LogController(LogController&&) = delete;
  LogController& operator=(LogController&&) = delete;
  ~LogController();

  // Watches the warning count and shows the initial state.
  void Start();
  // Shutdown step 1: every command disabled, the operations canceled, and no result applied
  // from here on. Idempotent.
  void Stop();

  // Commands; each does nothing while its enablement is off.
  void ShowLog();
  void ToggleDebugLogFile();
  void OpenLogFolder();
  void SaveDiagnostics();
  // View input: the Show Log window closed.
  void LogWindowClosed();

  [[nodiscard]] const LogState& state() const noexcept { return published_; }

  // What the enablement rules (log_controller.cpp) read.
  struct EnablementInputs {
    bool stopped = false;
    bool has_lines = false;
    std::size_t switching = 0;  // Debug Log File operations in flight.
    std::size_t opening = 0;    // Open Log Folder operations in flight.
    std::size_t saving = 0;     // Save Diagnostics operations in flight.
  };

 private:
  void ReadLines();
  void OnLines(std::uint64_t generation, Result<services::LogLines> lines);
  void OnWarnings(std::uint64_t generation, const services::Warnings& warnings);
  void OnLogFile(std::uint64_t generation, Result<std::optional<std::wstring>> file);
  void OnFolder(std::uint64_t generation, Result<void> opened);
  void OnSaved(std::uint64_t generation, Result<std::wstring> path);
  [[nodiscard]] bool Enabled(LogCommand command) const;
  void Publish();

  services::LogService& service_;
  LogView& view_;
  Notices& notices_;
  bool started_ = false;
  bool new_warnings_ = false;
  bool log_file_ = false;
  bool window_open_ = false;
  bool has_lines_ = false;
  services::Ticket lines_;
  services::Ticket switch_;
  services::Ticket folder_;
  services::Ticket save_;
  LogState published_;
};

}  // namespace qi::controllers
