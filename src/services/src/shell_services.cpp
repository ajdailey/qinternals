#include "qi/services/shell_services.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "abandonable_call.h"
#include "coalesced_watch.h"
#include "delivering_task.h"
#include "delivery.h"
#include "network_view_setting.h"
#include "processes_view_setting.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/log/diagnostics.h"
#include "qi/log/log.h"
#include "qi/native/folders.h"
#include "qi/native/system_info.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"
#include "qi/settings/store.h"
#include "qi/startup/about.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/operation.h"
#include "qi/workers/workers.h"
#include "restart.h"
#include "shared_settings.h"
#include "symbols.h"

namespace qi::services {
namespace {

using detail::DeliveringTask;
using detail::SharedSettings;
using detail::TicketOf;

constexpr std::uint32_t kErrorPathNotFound = 3;  // ERROR_PATH_NOT_FOUND
constexpr std::uint32_t kErrorBusy = 170;        // ERROR_BUSY
// How long Save Diagnostics waits for the log writer before it reads the file.
constexpr std::chrono::milliseconds kWrittenBound{2000};
constexpr std::wstring_view kComponent = L"services";

void Log(log::Log& log, LogLevel level, const std::wstring& message) noexcept {
  log.Write(level, kComponent, message);
}

[[nodiscard]] Error NoSettingsFolder(std::wstring operation) {
  return Error::Win32(kErrorPathNotFound, std::move(operation) + L": no settings folder");
}

[[nodiscard]] settings::ThemeSetting SettingOf(ThemeChoice theme) noexcept {
  switch (theme) {
    case ThemeChoice::kLight:
      return settings::ThemeSetting::kLight;
    case ThemeChoice::kDark:
      return settings::ThemeSetting::kDark;
    case ThemeChoice::kSystem:
      break;
  }
  return settings::ThemeSetting::kSystem;
}

[[nodiscard]] ThemeChoice ChoiceOf(settings::ThemeSetting theme) noexcept {
  switch (theme) {
    case settings::ThemeSetting::kLight:
      return ThemeChoice::kLight;
    case settings::ThemeSetting::kDark:
      return ThemeChoice::kDark;
    case settings::ThemeSetting::kSystem:
      break;
  }
  return ThemeChoice::kSystem;
}

// What every service keeps: the context and how it builds a Delivery.
class ServiceBase {
 protected:
  explicit ServiceBase(ShellContext context) : context_(std::move(context)) {}

  [[nodiscard]] const ShellContext& context() const noexcept { return context_; }

  template <typename T>
  [[nodiscard]] std::unique_ptr<detail::Delivery<T>> MakeDelivery(workers::TaskName name,
                                                                  std::uint64_t generation,
                                                                  BusyGuard busy, Busy stated,
                                                                  Completion<T> done) const {
    return std::make_unique<detail::Delivery<T>>(*context_.dispatcher, name, generation,
                                                 std::move(busy), stated, std::move(done));
  }

  // The settings folder held, created when missing; logs a failure at WARN.
  [[nodiscard]] Result<native::HeldDirectory> HoldSettingsFolder(std::wstring operation) const {
    if (context_.location == nullptr) {
      Error missing = NoSettingsFolder(std::move(operation));
      Log(*context_.log, LogLevel::kWarn, missing.ToString());
      return std::unexpected(std::move(missing));
    }
    Result<native::HeldDirectory> held = context_.location->Hold(settings::Create::kIfMissing);
    if (!held) {
      Log(*context_.log, LogLevel::kWarn,
          std::format(L"{}: settings folder not held: {}", operation, held.error().ToString()));
    }
    return held;
  }

 private:
  ShellContext context_;
};

class ShellSettingsService final : public SettingsService, ServiceBase {
 public:
  ShellSettingsService(ShellContext shell, std::shared_ptr<SharedSettings> shared)
      : ServiceBase(std::move(shell)),
        shared_(std::move(shared)),
        saves_(*context().dispatcher, L"saves watch") {
    if (context().store != nullptr && context().store->disabled()) {
      unsavable_ = {.error = context().store->disabled(), .for_the_run = true};
    }
    shared_->SetSaveListener([watch = saves_](const SaveState& state) { watch.Offer(state); });
  }

  [[nodiscard]] ThemeChoice theme() const override { return ChoiceOf(shared_->current().theme()); }

  void SaveTheme(ThemeChoice theme) override {
    shared_->Change([setting = SettingOf(theme)](const settings::Settings& current) {
      return current.WithTheme(setting);
    });
  }

  [[nodiscard]] ProcessesViewChoice processes_view() const override {
    return detail::ProcessesViewOf(shared_->current());
  }

  void SaveProcessesView(const ProcessesViewChoice& choice) override {
    shared_->Change([next = choice](const settings::Settings& current) {
      return detail::WithProcessesView(current, next);
    });
  }

  [[nodiscard]] SignatureOptions signature_options() const override {
    const settings::Settings current = shared_->current();
    return {.verify = current.Value(settings::kSignaturesVerifyKey) == L"true",
            .online = current.Value(settings::kSignaturesOnlineKey) != L"false"};
  }

  void SaveSignatureOptions(const SignatureOptions& options) override {
    shared_->Change([options](const settings::Settings& current) {
      return current.WithValue(settings::kSignaturesVerifyKey, options.verify ? L"true" : L"false")
          .WithValue(settings::kSignaturesOnlineKey, options.online ? L"true" : L"false");
    });
  }

  [[nodiscard]] NetworkViewChoice network_view() const override {
    return detail::NetworkViewOf(shared_->current());
  }

  void SaveResolve(bool resolve) override {
    shared_->Change([resolve](const settings::Settings& current) {
      return detail::WithResolve(current, resolve);
    });
  }

  void SaveNetworkColumns(const snapshot::NetworkLayout& columns,
                          const std::optional<NetworkOrder>& order) override {
    struct Chosen {
      snapshot::NetworkLayout columns;
      std::optional<NetworkOrder> order;
    };
    // Shared: the closure moves without a copy that could throw.
    const auto chosen = std::make_shared<const Chosen>(Chosen{.columns = columns, .order = order});
    shared_->Change([chosen](const settings::Settings& current) {
      return detail::WithNetworkColumns(current, chosen->columns, chosen->order);
    });
  }

  // Each Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket Flush(std::uint64_t generation, BusyGuard busy, Completion<void> done) override {
    return TicketOf(context().workers->Submit(
        workers::Pool::kIo, L"flush settings",
        DeliveringTask(
            MakeDelivery(L"flush settings result", generation, std::move(busy), Busy::kBusy,
                         std::move(done)),
            [shared = shared_](const std::stop_token& stop) { return shared->Flush(stop); })));
  }

  void WatchSaves(std::uint64_t generation, Updates<SaveState> updates) override {
    saves_.Watch(generation, std::move(updates));
    if (unsavable_.error) {
      saves_.Offer(unsavable_);
    }
  }
  void StopWatchingSaves() override { saves_.Stop(); }

  Ticket ReadAppMode(std::uint64_t generation, BusyGuard background,
                     Completion<bool> done) override {
    return TicketOf(context().workers->Submit(
        workers::Pool::kIo, L"app mode",
        DeliveringTask(MakeDelivery(L"app mode result", generation, std::move(background),
                                    Busy::kContinuous, std::move(done)),
                       [log = context().log](const std::stop_token& /*stop*/) {
                         Result<bool> dark = native::QueryAppsUseDarkTheme();
                         if (log->Enabled(LogLevel::kDebug)) {
                           Log(*log, LogLevel::kDebug,
                               dark ? std::format(L"app mode read: {}", *dark ? L"dark" : L"light")
                                    : std::format(L"app mode not read: {}",
                                                  dark.error().ToString()));
                         }
                         return dark;
                       })));
  }

 private:
  std::shared_ptr<SharedSettings> shared_;
  detail::CoalescedWatch<SaveState> saves_;
  SaveState unsavable_;  // Without an error, unless the load left saving disabled.
};

// The About lines as text, one fact per line.
[[nodiscard]] Result<std::vector<std::wstring>> AboutLinesOf(const ShellContext& context) {
  const Result<startup::AboutStrings> strings = startup::LoadAboutStrings();
  if (!strings) {
    return std::unexpected(strings.error());
  }
  return startup::FormatAbout(startup::QueryAboutInfo(context.location, context.symbols), *strings);
}

class ShellLogService final : public LogService, ServiceBase {
 public:
  ShellLogService(ShellContext shell, std::shared_ptr<SharedSettings> shared)
      : ServiceBase(std::move(shell)),
        shared_(std::move(shared)),
        warnings_(*context().dispatcher, L"warnings watch") {
    context().log->SetWarningListener([watch = warnings_, sink = context().log] {
      watch.Offer({.count = sink->WarningCount()});
    });
  }
  ShellLogService(const ShellLogService&) = delete;
  ShellLogService& operator=(const ShellLogService&) = delete;
  ShellLogService(ShellLogService&&) = delete;
  ShellLogService& operator=(ShellLogService&&) = delete;
  ~ShellLogService() override { context().log->SetWarningListener({}); }

  void WatchWarnings(std::uint64_t generation, Updates<Warnings> updates) override {
    warnings_.Watch(generation, std::move(updates));
    warnings_.Offer({.count = context().log->WarningCount()});
  }
  void StopWatchingWarnings() override { warnings_.Stop(); }
  void ResetWarnings() override { context().log->ResetWarnings(); }
  [[nodiscard]] std::optional<std::wstring> log_file() const override {
    return context().log->FilePath();
  }

  // Each Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket ReadRecentLines(std::uint64_t generation, BusyGuard busy,
                         Completion<LogLines> done) override {
    return TicketOf(context().workers->Submit(
        workers::Pool::kCpu, L"recent lines",
        DeliveringTask(MakeDelivery(L"recent lines result", generation, std::move(busy),
                                    Busy::kBusy, std::move(done)),
                       [log = context().log](const std::stop_token& /*stop*/) {
                         return Result<LogLines>(
                             std::make_shared<const std::vector<std::wstring>>(log->RecentLines()));
                       })));
  }

  Ticket SetDebugLogFile(bool attach, std::uint64_t generation, BusyGuard busy,
                         Completion<std::optional<std::wstring>> done) override {
    return TicketOf(context().workers->Submit(
        workers::Pool::kIo, L"debug log file",
        DeliveringTask(
            MakeDelivery(L"debug log file result", generation, std::move(busy), Busy::kBusy,
                         std::move(done)),
            [this, attach](const std::stop_token& /*stop*/) { return SwitchLogFile(attach); })));
  }

  Ticket OpenLogFolder(std::uint64_t generation, BusyGuard busy, Completion<void> done) override {
    return TicketOf(context().workers->Submit(
        workers::Pool::kIo, L"open log folder",
        DeliveringTask(MakeDelivery(L"open log folder result", generation, std::move(busy),
                                    Busy::kBusy, std::move(done)),
                       [this](const std::stop_token& /*stop*/) { return OpenLogs(); })));
  }

  Ticket SaveDiagnostics(std::uint64_t generation, BusyGuard busy,
                         Completion<std::wstring> done) override {
    return TicketOf(context().workers->Submit(
        workers::Pool::kIo, L"save diagnostics",
        DeliveringTask(MakeDelivery(L"save diagnostics result", generation, std::move(busy),
                                    Busy::kBusy, std::move(done)),
                       [this](const std::stop_token& /*stop*/) { return WriteBundle(); })));
  }

 private:
  // Worker: the attach or detach, then the log.file setting.
  [[nodiscard]] Result<std::optional<std::wstring>> SwitchLogFile(bool attach) {
    if (!attach) {
      context().log->DetachFile();
      shared_->ChangeOnWorker([](const settings::Settings& s) { return s.WithLogFile(false); });
      Log(*context().log, LogLevel::kInfo, L"debug log file detached");
      return std::nullopt;
    }
    Result<native::HeldDirectory> held = HoldSettingsFolder(L"debug log file");
    if (!held) {
      return std::unexpected(held.error());
    }
    Result<std::wstring> path = context().log->AttachFile(*held, context().program);
    if (!path) {
      return std::unexpected(path.error());  // AttachFile logged it, but for ERROR_BUSY.
    }
    shared_->ChangeOnWorker([](const settings::Settings& s) { return s.WithLogFile(true); });
    return std::optional<std::wstring>(*std::move(path));
  }

  // Worker: the logs folder created owner-only, then opened in the shell.
  [[nodiscard]] Result<void> OpenLogs() {
    Result<native::HeldDirectory> held = HoldSettingsFolder(L"open log folder");
    if (!held) {
      return std::unexpected(held.error());
    }
    const Result<native::HeldDirectory> logs =
        native::HeldDirectory::CreateOwnerOnly(*held, log::kLogsFolderName);
    if (!logs) {
      Log(*context().log, LogLevel::kWarn,
          std::format(L"log folder not created: {}", logs.error().ToString()));
      return std::unexpected(logs.error());
    }
    Result<void> opened = context().launcher->Open(logs->path());
    if (!opened) {
      Log(*context().log, LogLevel::kWarn,
          std::format(L"log folder not opened: {}", opened.error().ToString()));
    }
    return opened;
  }

  // Worker: the diagnostics zip.
  [[nodiscard]] Result<std::wstring> WriteBundle() {
    Result<native::HeldDirectory> held = HoldSettingsFolder(L"save diagnostics");
    if (!held) {
      return std::unexpected(held.error());
    }
    log::DiagnosticsInput input{.settings_file_name = std::wstring(settings::kSettingsFileName),
                                .withheld_keys = {settings::kWithheldFromDiagnostics.begin(),
                                                  settings::kWithheldFromDiagnostics.end()},
                                .probe_report = context().probe_report};
    if (const std::optional<std::wstring> file = context().log->FilePath()) {
      static_cast<void>(context().log->WaitWritten(kWrittenBound));
      input.log_file_name = std::filesystem::path(*file).filename().wstring();
    } else {
      input.recent_lines = context().log->RecentLines();
    }
    const Result<std::vector<std::wstring>> about = AboutLinesOf(context());
    if (about) {
      for (const std::wstring& line : *about) {
        input.windows.append(line).append(L"\r\n");
      }
    } else {
      input.windows = about.error().ToString();
    }
    // Whether a server is set, never its URL.
    const SymbolChoice symbols = SymbolChoiceOf(shared_->current(), context().location);
    input.windows += std::format(L"Symbol server: {}; cache: {}\r\n",
                                 symbols.server.empty() ? L"none" : L"set", symbols.cache);
    const log::NoCaptureStatistics statistics;
    Result<std::wstring> path = log::WriteDiagnostics(*held, input, statistics);
    if (path) {
      Log(*context().log, LogLevel::kInfo, std::format(L"diagnostics saved to {}", *path));
    } else {
      Log(*context().log, LogLevel::kWarn,
          std::format(L"diagnostics not saved: {}", path.error().ToString()));
    }
    return path;
  }

  std::shared_ptr<SharedSettings> shared_;
  detail::CoalescedWatch<Warnings> warnings_;
};

class ShellAboutService final : public AboutService, ServiceBase {
 public:
  explicit ShellAboutService(ShellContext shell) : ServiceBase(std::move(shell)) {}

  // Each Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket ReadAbout(std::uint64_t generation, BusyGuard busy, Completion<AboutLines> done) override {
    return TicketOf(context().workers->Submit(
        workers::Pool::kIo, L"about",
        DeliveringTask(
            MakeDelivery(L"about result", generation, std::move(busy), Busy::kBusy,
                         std::move(done)),
            [context = context()](const std::stop_token& /*stop*/) -> Result<AboutLines> {
              Result<std::vector<std::wstring>> lines = AboutLinesOf(context);
              if (!lines) {
                return std::unexpected(lines.error());
              }
              return std::make_shared<const std::vector<std::wstring>>(*std::move(lines));
            })));
  }

  Ticket OpenProjectPage(std::uint64_t generation, BusyGuard busy, Completion<void> done) override {
    return TicketOf(context().workers->Submit(
        workers::Pool::kIo, L"open link",
        DeliveringTask(MakeDelivery(L"open link result", generation, std::move(busy), Busy::kBusy,
                                    std::move(done)),
                       [context = context()](const std::stop_token& /*stop*/) {
                         Result<void> opened = context.launcher->Open(std::wstring(kProjectUrl));
                         if (!opened) {
                           Log(*context.log, LogLevel::kWarn,
                               std::format(L"project page not opened: {}",
                                           opened.error().ToString()));
                         }
                         return opened;
                       })));
  }
};

// Launcher::ShowInFolder of `file`, on a thread of its own that the shutdown can leave behind: a
// server that does not answer holds the call. `showing` is set while such a thread runs, so at
// most one is alive: ERROR_BUSY then. ERROR_CANCELLED once `stop` is requested.
[[nodiscard]] Result<void> ShowInFolder(const ShellContext& context, const std::wstring& file,
                                        const std::shared_ptr<std::atomic<bool>>& showing,
                                        const std::stop_token& stop) {
  if (showing->exchange(true)) {
    return std::unexpected(Error::Win32(kErrorBusy, L"an earlier file location is still opening"));
  }
  // Cleared once the call has returned or will never be made.
  std::shared_ptr<void> claim(nullptr, [showing](void* /*none*/) { showing->store(false); });
  const auto call = std::make_shared<detail::AbandonableCall<void>>(
      [launcher = context.launcher, path = file, held = std::move(claim)] {
        return launcher->ShowInFolder(path);
      },
      stop);
  const workers::OperationHandle thread = context.workers->DedicatedAbandonable(
      L"file-location", [call](const std::stop_token& /*stop*/) { call->Run(); });
  if (thread.status() == workers::OperationStatus::kRefused) {
    return std::unexpected(Error::Win32(kErrorCancelled, L"file location canceled"));
  }
  return call->Wait();
}

class ShellFileService final : public FileService, ServiceBase {
 public:
  explicit ShellFileService(ShellContext shell) : ServiceBase(std::move(shell)) {}

  // The Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket OpenFileLocation(std::wstring path, std::uint64_t generation, BusyGuard busy,
                          Completion<void> done) override {
    return TicketOf(context().workers->Submit(
        workers::Pool::kIo, L"open file location",
        DeliveringTask(MakeDelivery(L"open file location result", generation, std::move(busy),
                                    Busy::kBusy, std::move(done)),
                       [context = context(), file = std::move(path),
                        showing = showing_](const std::stop_token& stop) {
                         Result<void> shown = ShowInFolder(context, file, showing, stop);
                         if (!shown && !stop.stop_requested()) {
                           Log(*context.log, LogLevel::kWarn,
                               std::format(L"file location not opened: {}",
                                           shown.error().ToString()));
                         }
                         return shown;
                       })));
  }

 private:
  std::shared_ptr<std::atomic<bool>> showing_ = std::make_shared<std::atomic<bool>>(false);
};

}  // namespace

ShellServices MakeShellServices(const ShellContext& context, const settings::Settings& initial) {
  const auto shared = std::make_shared<SharedSettings>(context, initial);
  context.workers->AddShutdownStep(workers::Phase::kRelease, L"settings",
                                   [weak = std::weak_ptr(shared)] {
                                     if (const auto settings = weak.lock()) {
                                       settings->SaveAtExit();
                                     }
                                   });
  return {.settings = std::make_unique<ShellSettingsService>(context, shared),
          .log = std::make_unique<ShellLogService>(context, shared),
          .about = std::make_unique<ShellAboutService>(context),
          .restart = detail::MakeRestartService(context),
          .files = std::make_unique<ShellFileService>(context),
          .symbols = detail::MakeSymbolService(context, shared)};
}

}  // namespace qi::services
