#include "qi/controllers/shell_controller.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "qi/common/expected.h"
#include "qi/services/busy.h"
#include "qi/services/file_service.h"
#include "qi/services/operation.h"
#include "qi/services/restart_service.h"
#include "qi/services/settings_service.h"

namespace qi::controllers {
namespace {

using services::ThemeChoice;

// Operation kinds: one generation and in-flight count each.
enum class Operation : std::uint8_t { kAppMode, kRestart, kFileLocation, kSaves };
constexpr std::size_t kOperationCount = 4;

[[nodiscard]] constexpr std::size_t KindOf(Operation operation) noexcept {
  return static_cast<std::size_t>(operation);
}

using Inputs = ShellController::EnablementInputs;

struct Rule {
  ShellCommand command;
  bool (*enabled)(const Inputs&);
};

constexpr bool kNotYet = false;  // A toolbar command a later batch implements.

// The enablement table: one rule per command, in ShellCommand order.
constexpr std::array<Rule, kShellCommandCount> kRules{{
    {.command = ShellCommand::kExit, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ShellCommand::kThemeLight, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ShellCommand::kThemeDark,
     .enabled = [](const Inputs& in) { return !in.stopped && in.dark_available; }},
    {.command = ShellCommand::kThemeSystem,
     .enabled = [](const Inputs& in) { return !in.stopped && in.dark_available; }},
    {.command = ShellCommand::kOpenCapture, .enabled = [](const Inputs&) { return kNotYet; }},
    {.command = ShellCommand::kSaveCapture, .enabled = [](const Inputs&) { return kNotYet; }},
    {.command = ShellCommand::kCapture, .enabled = [](const Inputs&) { return kNotYet; }},
    {.command = ShellCommand::kAutoscroll, .enabled = [](const Inputs&) { return kNotYet; }},
    {.command = ShellCommand::kClear, .enabled = [](const Inputs&) { return kNotYet; }},
    {.command = ShellCommand::kFilter, .enabled = [](const Inputs&) { return kNotYet; }},
    {.command = ShellCommand::kHighlight, .enabled = [](const Inputs&) { return kNotYet; }},
    {.command = ShellCommand::kFindHandle, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ShellCommand::kUnlock, .enabled = [](const Inputs&) { return kNotYet; }},
    {.command = ShellCommand::kProperties, .enabled = [](const Inputs&) { return kNotYet; }},
    {.command = ShellCommand::kKill, .enabled = [](const Inputs&) { return kNotYet; }},
    {.command = ShellCommand::kRestartAsAdministrator,
     .enabled = [](const Inputs& in) { return !in.stopped && !in.elevated && !in.restarting; }},
    {.command = ShellCommand::kHideBanner,
     .enabled = [](const Inputs& in) { return !in.stopped && !in.elevated; }},
    {.command = ShellCommand::kOpenFileLocation,
     .enabled = [](const Inputs& in) { return !in.stopped && !in.opening; }},
}};

[[nodiscard]] consteval bool RulesFollowTheCommands() {
  for (std::size_t i = 0; i < kRules.size(); ++i) {
    if (static_cast<std::size_t>(kRules.at(i).command) != i) {
      return false;
    }
  }
  return true;
}
static_assert(RulesFollowTheCommands(), "one rule per ShellCommand, in order");

}  // namespace

ShellController::ShellController(services::SettingsService& service,
                                 services::RestartService& restart, services::FileService& files,
                                 ShellView& view, ShellFacts facts)
    : ControllerBase(kOperationCount),
      service_(service),
      restart_service_(restart),
      files_(files),
      view_(view),
      facts_(facts),
      banner_(!facts.elevated),
      theme_(facts.dark_available ? service.theme() : ThemeChoice::kLight) {}

ShellController::~ShellController() {
  if (!stopped()) {
    app_mode_.Cancel();
    restart_.Cancel();
    file_location_.Cancel();
    if (started_) {
      service_.StopWatchingSaves();
    }
  }
}

void ShellController::Start() {
  if (started_ || stopped()) {
    return;
  }
  started_ = true;
  service_.WatchSaves(
      NextGeneration(KindOf(Operation::kSaves)),
      WhileAlive([this](std::uint64_t generation, const services::SaveState& state) {
        OnSaves(generation, state);
      }));
  if (!facts_.dark_available) {
    Notify(NoticeKind::kDarkUnavailable, {}, false);
    return;
  }
  if (theme_ == ThemeChoice::kSystem) {
    ReadAppMode();
  }
  Publish();
}

void ShellController::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  app_mode_.Cancel();
  app_mode_ = services::Ticket();
  restart_.Cancel();
  restart_ = services::Ticket();
  file_location_.Cancel();
  file_location_ = services::Ticket();
  if (started_) {
    service_.StopWatchingSaves();
  }
  Publish();
}

void ShellController::OnSaves(std::uint64_t generation, const services::SaveState& state) {
  if (stopped() || !IsCurrent(KindOf(Operation::kSaves), generation)) {
    return;
  }
  if (!state.unusable_folder.empty()) {
    if (state.error) {
      Notify(NoticeKind::kSettingsFolderNotOpened, state.error->ToString(), true);
    } else {
      Notify(NoticeKind::kSettingsFolderUnusable, state.unusable_folder, true);
    }
  } else if (state.error) {
    Notify(state.for_the_run ? NoticeKind::kSettingsUnsavable : NoticeKind::kSettingsUnsaved,
           state.error->ToString(), true);
  } else if (notice_ && notice_->kind == NoticeKind::kSettingsUnsaved) {
    DismissNotice(notice_->serial);
  }
}

void ShellController::RestartAsAdministrator() {
  if (!Enabled(ShellCommand::kRestartAsAdministrator)) {
    return;
  }
  // The elevated instance reads the settings file at its start: the newest choices go there first.
  restart_ = service_.Flush(NextGeneration(KindOf(Operation::kRestart)),
                            Enter(KindOf(Operation::kRestart), services::Busy::kBusy),
                            WhileAlive([this](std::uint64_t generation, const Result<void>& saved) {
                              OnFlushed(generation, saved);
                            }));
  Publish();
}

void ShellController::OnFlushed(std::uint64_t generation, const Result<void>& saved) {
  if (stopped() || !IsCurrent(KindOf(Operation::kRestart), generation)) {
    return;
  }
  restart_ = services::Ticket();
  if (!saved) {
    Notify(NoticeKind::kRestartUnsaved, saved.error().ToString(), true);
    return;
  }
  restart_ = restart_service_.Restart(
      NextGeneration(KindOf(Operation::kRestart)),
      Enter(KindOf(Operation::kRestart), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t launched, const Result<void>& started) {
        OnRestarted(launched, started);
      }));
  Publish();
}

void ShellController::OnRestarted(std::uint64_t generation, const Result<void>& started) {
  if (stopped() || !IsCurrent(KindOf(Operation::kRestart), generation)) {
    return;
  }
  restart_ = services::Ticket();
  if (started) {
    restarted_ = true;
    Publish();
    view_.CloseWindow();
    return;
  }
  // Only Stop cancels a restart, and it applies no result: this is the prompt's answer.
  const bool declined = started.error().code() == services::kErrorCancelled;
  Notify(declined ? NoticeKind::kRestartDeclined : NoticeKind::kRestartFailed,
         declined ? std::wstring() : started.error().ToString(), !declined);
}

void ShellController::HideBanner() {
  if (Enabled(ShellCommand::kHideBanner) && banner_) {
    banner_ = false;
    Publish();
  }
}

void ShellController::OpenFileLocation(std::wstring path) {
  if (!Enabled(ShellCommand::kOpenFileLocation) || path.empty()) {
    return;
  }
  file_location_ = files_.OpenFileLocation(
      std::move(path), NextGeneration(KindOf(Operation::kFileLocation)),
      Enter(KindOf(Operation::kFileLocation), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t generation, const Result<void>& shown) {
        if (!IsCurrent(KindOf(Operation::kFileLocation), generation)) {
          return;
        }
        file_location_ = services::Ticket();
        if (shown) {
          Publish();  // The busy count fell.
        } else {
          Notify(NoticeKind::kFileLocationFailed, shown.error().ToString(), true);
        }
      }));
  Publish();
}

void ShellController::Exit() {
  if (Enabled(ShellCommand::kExit)) {
    view_.CloseWindow();
  }
}

void ShellController::SelectTheme(ThemeChoice theme) {
  const ShellCommand command = theme == ThemeChoice::kLight  ? ShellCommand::kThemeLight
                               : theme == ThemeChoice::kDark ? ShellCommand::kThemeDark
                                                             : ShellCommand::kThemeSystem;
  if (!Enabled(command) || theme == theme_) {
    return;
  }
  // The choice is taken after the calls that can throw, so a failed one can be repeated.
  service_.SaveTheme(theme);
  if (theme == ThemeChoice::kSystem) {
    ReadAppMode();
  }
  theme_ = theme;
  Publish();
}

void ShellController::AppModeChanged() {
  if (!stopped() && started_ && facts_.dark_available && theme_ == ThemeChoice::kSystem) {
    ReadAppMode();
    Publish();  // The background count rose.
  }
}

void ShellController::DismissNotice(std::uint64_t serial) {
  if (stopped() || !notice_ || notice_->serial != serial) {
    return;
  }
  notice_.reset();
  Publish();
}

void ShellController::Notify(NoticeKind kind, std::wstring detail, bool warning) {
  if (stopped()) {
    return;
  }
  notice_ = Notice{
      .kind = kind, .detail = std::move(detail), .warning = warning, .serial = next_serial_++};
  Publish();
}

void ShellController::ReadAppMode() {
  app_mode_.Cancel();
  app_mode_ = service_.ReadAppMode(NextGeneration(KindOf(Operation::kAppMode)),
                                   Enter(KindOf(Operation::kAppMode), services::Busy::kContinuous),
                                   WhileAlive([this](std::uint64_t generation, Result<bool> dark) {
                                     OnAppMode(generation, std::move(dark));
                                   }));
}

void ShellController::OnAppMode(std::uint64_t generation, Result<bool> dark) {
  if (stopped()) {
    return;  // Stop published last.
  }
  if (!IsCurrent(KindOf(Operation::kAppMode), generation)) {
    Publish();  // The background count fell.
    return;
  }
  app_mode_ = services::Ticket();
  // A failed read keeps the last mode read; Light before the first.
  if (dark) {
    app_dark_ = *dark;
  }
  Publish();
}

bool ShellController::Enabled(ShellCommand command) const {
  const Inputs inputs{.stopped = stopped(),
                      .dark_available = facts_.dark_available,
                      .elevated = facts_.elevated,
                      .restarting = restarted_ || in_flight(KindOf(Operation::kRestart)) > 0,
                      .opening = in_flight(KindOf(Operation::kFileLocation)) > 0};
  return kRules.at(static_cast<std::size_t>(command)).enabled(inputs);
}

void ShellController::Publish() {
  ShellState next{
      .theme = theme_,
      .dark = theme_ == ThemeChoice::kDark || (theme_ == ThemeChoice::kSystem && app_dark_),
      .dark_available = facts_.dark_available,
      .banner = banner_,
      .notice = notice_,
      .busy_count = busy_count(),
      .background_count = background_count(),
      .enablement = {}};
  for (std::size_t i = 0; i < kShellCommandCount; ++i) {
    const auto command = static_cast<ShellCommand>(i);
    next.enablement.Set(command, Enabled(command));
  }
  if (next == published_) {
    return;
  }
  published_ = std::move(next);
  view_.ShowShellState(published_);
}

}  // namespace qi::controllers
