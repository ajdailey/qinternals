#pragma once

#include <cstdint>
#include <string>

namespace qi::controllers {

// What a status-bar notice reports; the view words it from its string table.
enum class NoticeKind : std::uint8_t {
  kDarkUnavailable,     // The dark-mode interfaces are unavailable: Light only.
  kLogFileFailed,       // detail: the error.
  kLogFolderFailed,     // detail: the error.
  kDiagnosticsSaved,    // detail: the zip's path.
  kDiagnosticsFailed,   // detail: the error.
  kAboutFailed,         // detail: the error.
  kProjectPageFailed,   // detail: the error.
  kRefreshFailed,       // detail: the error.
  kFileLocationFailed,  // detail: the error.
  kSettingsUnsaved,     // A choice was not saved; a later save writes it. detail: the error.
  kSettingsUnsavable,   // No choice is saved for the rest of the run. detail: the error.
  kRestartUnsaved,      // Not restarted: the settings were not saved. detail: the error.
  kRestartDeclined,     // The administrator prompt was declined.
  kRestartFailed,       // detail: the error.
  kSymbolServerSet,     // The first symbol server set: requests now go to it. detail: its URL.
  kSignaturesOnline,    // Verify Signatures is on, and certificate servers are asked.
  kSignature,           // A Verify Signature. detail: the file, the signer and the verdict.
  kSignatureFailed,     // The check could not be made. detail: the error.
  // The process list is sorted by a column of the files: each one is read, or its signature
  // checked. detail: how many are left.
  kSortReadsFiles,
  kSortChecksSignatures,
  // No settings and no log file for the run, which is elevated: the folder is not confirmed to be
  // the user's (detail: the folder), or could not be opened (detail: the error).
  kSettingsFolderUnusable,
  kSettingsFolderNotOpened,
  // The network or the disk counters session did not start, or its consumer ended. detail: the
  // error.
  kCountersUnavailable,
  kDiskCountersUnavailable,
  // A table of the network list's snapshot could not be read: its rows are missing. detail: the
  // error.
  kNetworkTableFailed,
};

// Unsolicited information: shown in the status bar's notice area, never in a modal. A later
// notice replaces it; `serial` tells a dismissal of this notice from one of a later notice.
struct Notice {
  NoticeKind kind = NoticeKind::kDarkUnavailable;
  std::wstring detail;
  bool warning = false;  // A failure; the view marks it.
  std::uint64_t serial = 0;

  friend bool operator==(const Notice&, const Notice&) = default;
};

// Where a controller sends a notice: the main window's controller. Called on the controller
// thread.
class Notices {
 public:
  Notices() = default;
  Notices(const Notices&) = delete;
  Notices& operator=(const Notices&) = delete;
  Notices(Notices&&) = delete;
  Notices& operator=(Notices&&) = delete;

  // Shows `kind` with `detail`; the notice's serial is assigned here.
  virtual void Notify(NoticeKind kind, std::wstring detail, bool warning) = 0;

 protected:
  ~Notices() = default;
};

}  // namespace qi::controllers
