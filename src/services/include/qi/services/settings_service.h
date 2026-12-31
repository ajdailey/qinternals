#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>

#include "qi/common/error.h"
#include "qi/native/values.h"
#include "qi/services/busy.h"
#include "qi/services/network_choices.h"
#include "qi/services/operation.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/highlight.h"

namespace qi::services {

// View > Theme: Light, Dark, or System, which follows Windows' app mode.
enum class ThemeChoice : std::uint8_t { kLight, kDark, kSystem };

// View > Update Interval's choices.
inline constexpr std::array<std::chrono::milliseconds, 5> kUpdateIntervals{
    std::chrono::milliseconds{500}, std::chrono::milliseconds{1000},
    std::chrono::milliseconds{2000}, std::chrono::milliseconds{5000},
    std::chrono::milliseconds{10000}};
inline constexpr std::chrono::milliseconds kDefaultUpdateInterval{1000};

// The lower pane's view: View > Lower Pane.
enum class LowerView : std::uint8_t { kHandles, kModules };

// How the program checks signatures.
struct SignatureOptions {
  // Options > Verify Signatures: the rows on screen are checked by themselves. Off, only what the
  // user asks for is.
  bool verify = false;
  // Options > Check Revocation Online, for every check: Windows asks the servers the certificates
  // name for revocation data and missing issuer certificates. Off, no server is asked.
  bool online = true;

  [[nodiscard]] native::RevocationMode mode() const noexcept {
    return online ? native::RevocationMode::kOnline : native::RevocationMode::kCacheOnly;
  }

  friend bool operator==(const SignatureOptions&, const SignatureOptions&) = default;
};

// What the Processes tab keeps between runs.
struct ProcessesViewChoice {
  snapshot::ProcessOrder order;
  bool show_pseudo_rows = true;
  snapshot::ColumnLayout columns;
  snapshot::ColumnSets column_sets;
  snapshot::HighlightPalette highlights;
  bool heatmap = false;
  std::chrono::milliseconds interval = kDefaultUpdateInterval;
  bool lower_pane = true;  // View > Show Lower Pane.
  LowerView lower_view = LowerView::kHandles;

  friend bool operator==(const ProcessesViewChoice&, const ProcessesViewChoice&) = default;
};

// Whether the choices reach the settings file.
struct SaveState {
  std::optional<Error> error{};  // Why the last save failed; none: it succeeded.
  // The error lasts for the run: no choice is saved. Otherwise the choices are kept and a later
  // save writes them.
  bool for_the_run = false;
  // Not empty: the run has no settings folder and saves nothing, because it runs as administrator
  // and this folder could not be opened (`error`) or is not confirmed to be the user's (no error).
  std::wstring unusable_folder{};
};

// The settings the controllers change, and Windows' app mode. Called on the controller thread.
class SettingsService : public NetworkChoices {
 public:
  SettingsService() = default;
  SettingsService(const SettingsService&) = delete;
  SettingsService& operator=(const SettingsService&) = delete;
  SettingsService(SettingsService&&) = delete;
  SettingsService& operator=(SettingsService&&) = delete;
  virtual ~SettingsService() = default;

  // The theme qinternals.conf held at start.
  [[nodiscard]] virtual ThemeChoice theme() const = 0;
  // Continuous: saves `theme` as view.theme on the I/O pool. Saves run one at a time, each
  // writing the newest settings; a failure is logged at WARN by the store. A choice that was not
  // saved is kept: a few tries follow, then the next choice, Flush and the end of the program write
  // it.
  virtual void SaveTheme(ThemeChoice theme) = 0;
  // The Processes tab's choices qinternals.conf held at start.
  [[nodiscard]] virtual ProcessesViewChoice processes_view() const = 0;
  // Continuous: saves `choice` under the processes. keys (settings README), as SaveTheme saves.
  virtual void SaveProcessesView(const ProcessesViewChoice& choice) = 0;
  // The signature options qinternals.conf held at start.
  [[nodiscard]] virtual SignatureOptions signature_options() const = 0;
  // Continuous: saves `options` under the signatures. keys, as SaveTheme saves.
  virtual void SaveSignatureOptions(const SignatureOptions& options) = 0;
  // The Network tab's choices qinternals.conf held at start. NetworkChoices saves them, as
  // SaveTheme saves.
  [[nodiscard]] virtual NetworkViewChoice network_view() const = 0;
  // Busy: writes the newest settings on the I/O pool, after a save in progress, when a choice is
  // not in the file yet, and completes with the write's result; otherwise writes nothing and
  // succeeds, as without a settings folder. While the store saves nothing (a folder that refuses
  // writes, a file of a later version), a choice it did not take fails the next Flush, whichever
  // write met it, and only that one: a caller that asks again goes on without the choice.
  [[nodiscard]] virtual Ticket Flush(std::uint64_t generation, BusyGuard busy,
                                     Completion<void> done) = 0;
  // Continuous: the first of several failed saves, a failure that turns out to last for the run,
  // and the save that ends them, coalesced, until StopWatchingSaves or a later WatchSaves, which
  // replaces `updates`. A load that left saving disabled for the run is delivered at once. Nothing
  // while every save succeeds.
  virtual void WatchSaves(std::uint64_t generation, Updates<SaveState> updates) = 0;
  virtual void StopWatchingSaves() = 0;
  // Continuous: whether Windows' app mode is dark, read on the I/O pool. `background` must not
  // raise the busy count (Busy::kContinuous, or empty); otherwise std::logic_error and nothing
  // runs. It is released on the controller thread before `done` runs.
  [[nodiscard]] virtual Ticket ReadAppMode(std::uint64_t generation, BusyGuard background,
                                           Completion<bool> done) = 0;
};

}  // namespace qi::services
