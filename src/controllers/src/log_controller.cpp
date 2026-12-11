#include "qi/controllers/log_controller.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "qi/common/expected.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"

namespace qi::controllers {
namespace {

// Operation kinds: one generation and in-flight count each.
enum class Operation : std::uint8_t { kWarnings, kLines, kLogFile, kFolder, kDiagnostics };
constexpr std::size_t kOperationCount = 5;

[[nodiscard]] constexpr std::size_t KindOf(Operation operation) noexcept {
  return static_cast<std::size_t>(operation);
}

using Inputs = LogController::EnablementInputs;

struct Rule {
  LogCommand command;
  bool (*enabled)(const Inputs&);
};

// The enablement table: one rule per command, in LogCommand order.
constexpr std::array<Rule, kLogCommandCount> kRules{{
    {.command = LogCommand::kShowLog, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = LogCommand::kCopyLog,
     .enabled = [](const Inputs& in) { return !in.stopped && in.has_lines; }},
    {.command = LogCommand::kDebugLogFile,
     .enabled = [](const Inputs& in) { return !in.stopped && in.switching == 0; }},
    {.command = LogCommand::kOpenLogFolder,
     .enabled = [](const Inputs& in) { return !in.stopped && in.opening == 0; }},
    {.command = LogCommand::kSaveDiagnostics,
     .enabled = [](const Inputs& in) { return !in.stopped && in.saving == 0; }},
}};

[[nodiscard]] consteval bool RulesFollowTheCommands() {
  for (std::size_t i = 0; i < kRules.size(); ++i) {
    if (static_cast<std::size_t>(kRules.at(i).command) != i) {
      return false;
    }
  }
  return true;
}
static_assert(RulesFollowTheCommands(), "one rule per LogCommand, in order");

[[nodiscard]] bool Canceled(const Error& error) noexcept {
  return error.code() == services::kErrorCancelled;
}

}  // namespace

LogController::LogController(services::LogService& service, LogView& view, Notices& notices)
    : ControllerBase(kOperationCount), service_(service), view_(view), notices_(notices) {}

LogController::~LogController() {
  if (!stopped()) {
    lines_.Cancel();
    switch_.Cancel();
    folder_.Cancel();
    save_.Cancel();
    if (started_) {
      service_.StopWatchingWarnings();
    }
  }
}

void LogController::Start() {
  if (started_ || stopped()) {
    return;
  }
  started_ = true;
  log_file_ = service_.log_file().has_value();
  service_.WatchWarnings(
      NextGeneration(KindOf(Operation::kWarnings)),
      WhileAlive([this](std::uint64_t generation, const services::Warnings& warnings) {
        OnWarnings(generation, warnings);
      }));
  Publish();
}

void LogController::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  for (services::Ticket* ticket : {&lines_, &switch_, &folder_, &save_}) {
    ticket->Cancel();
    *ticket = services::Ticket();
  }
  if (started_) {
    service_.StopWatchingWarnings();
  }
  Publish();
}

void LogController::ShowLog() {
  if (!Enabled(LogCommand::kShowLog)) {
    return;
  }
  window_open_ = true;
  new_warnings_ = false;
  service_.ResetWarnings();
  view_.OpenLogWindow();
  ReadLines();
  Publish();
}

void LogController::LogWindowClosed() {
  if (stopped() || !window_open_) {
    return;
  }
  window_open_ = false;
  has_lines_ = false;
  lines_.Cancel();
  lines_ = services::Ticket();
  static_cast<void>(NextGeneration(KindOf(Operation::kLines)));  // Drops a read in flight.
  Publish();
}

void LogController::ToggleDebugLogFile() {
  if (!Enabled(LogCommand::kDebugLogFile)) {
    return;
  }
  switch_ = service_.SetDebugLogFile(
      !log_file_, NextGeneration(KindOf(Operation::kLogFile)),
      Enter(KindOf(Operation::kLogFile), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t generation, Result<std::optional<std::wstring>> file) {
        OnLogFile(generation, std::move(file));
      }));
  Publish();
}

void LogController::OpenLogFolder() {
  if (!Enabled(LogCommand::kOpenLogFolder)) {
    return;
  }
  folder_ =
      service_.OpenLogFolder(NextGeneration(KindOf(Operation::kFolder)),
                             Enter(KindOf(Operation::kFolder), services::Busy::kBusy),
                             WhileAlive([this](std::uint64_t generation, Result<void> opened) {
                               OnFolder(generation, std::move(opened));
                             }));
  Publish();
}

void LogController::SaveDiagnostics() {
  if (!Enabled(LogCommand::kSaveDiagnostics)) {
    return;
  }
  save_ = service_.SaveDiagnostics(
      NextGeneration(KindOf(Operation::kDiagnostics)),
      Enter(KindOf(Operation::kDiagnostics), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t generation, Result<std::wstring> path) {
        OnSaved(generation, std::move(path));
      }));
  Publish();
}

void LogController::ReadLines() {
  lines_.Cancel();
  lines_ = service_.ReadRecentLines(
      NextGeneration(KindOf(Operation::kLines)),
      Enter(KindOf(Operation::kLines), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t generation, Result<services::LogLines> lines) {
        OnLines(generation, std::move(lines));
      }));
}

void LogController::OnLines(std::uint64_t generation, Result<services::LogLines> lines) {
  if (stopped()) {
    return;  // Stop published last.
  }
  if (IsCurrent(KindOf(Operation::kLines), generation)) {
    lines_ = services::Ticket();
    if (lines && *lines) {
      has_lines_ = !(*lines)->empty();
      view_.ShowLogLines(*lines);
    }
  }
  Publish();
}

void LogController::OnWarnings(std::uint64_t generation, const services::Warnings& warnings) {
  if (!IsCurrent(KindOf(Operation::kWarnings), generation)) {
    return;
  }
  new_warnings_ = warnings.count > 0;
  Publish();
}

void LogController::OnLogFile(std::uint64_t generation, Result<std::optional<std::wstring>> file) {
  if (stopped()) {
    return;  // Stop published last.
  }
  if (IsCurrent(KindOf(Operation::kLogFile), generation)) {
    switch_ = services::Ticket();
    if (file) {
      log_file_ = file->has_value();
    } else if (!Canceled(file.error())) {
      notices_.Notify(NoticeKind::kLogFileFailed, file.error().ToString(), true);
    }
  }
  Publish();
}

void LogController::OnFolder(std::uint64_t generation, Result<void> opened) {
  if (stopped()) {
    return;  // Stop published last.
  }
  if (IsCurrent(KindOf(Operation::kFolder), generation)) {
    folder_ = services::Ticket();
    if (!opened && !Canceled(opened.error())) {
      notices_.Notify(NoticeKind::kLogFolderFailed, opened.error().ToString(), true);
    }
  }
  Publish();
}

void LogController::OnSaved(std::uint64_t generation, Result<std::wstring> path) {
  if (stopped()) {
    return;  // Stop published last.
  }
  if (IsCurrent(KindOf(Operation::kDiagnostics), generation)) {
    save_ = services::Ticket();
    if (path) {
      notices_.Notify(NoticeKind::kDiagnosticsSaved, *std::move(path), false);
    } else if (!Canceled(path.error())) {
      notices_.Notify(NoticeKind::kDiagnosticsFailed, path.error().ToString(), true);
    }
  }
  Publish();
}

bool LogController::Enabled(LogCommand command) const {
  const Inputs inputs{.stopped = stopped(),
                      .has_lines = has_lines_,
                      .switching = in_flight(KindOf(Operation::kLogFile)),
                      .opening = in_flight(KindOf(Operation::kFolder)),
                      .saving = in_flight(KindOf(Operation::kDiagnostics))};
  return kRules.at(static_cast<std::size_t>(command)).enabled(inputs);
}

void LogController::Publish() {
  LogState next{.new_warnings = new_warnings_,
                .log_file = log_file_,
                .window_open = window_open_,
                .has_lines = has_lines_,
                .busy_count = busy_count(),
                .background_count = background_count(),
                .enablement = {}};
  for (std::size_t i = 0; i < kLogCommandCount; ++i) {
    const auto command = static_cast<LogCommand>(i);
    next.enablement.Set(command, Enabled(command));
  }
  if (next == published_) {
    return;
  }
  published_ = next;
  view_.ShowLogState(published_);
}

}  // namespace qi::controllers
