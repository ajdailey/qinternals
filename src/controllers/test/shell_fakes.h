// Fakes for the controllers' tests: the shell services the test completes through the
// ManualDispatcher as the real ones post (the guard released before the completion), views and
// a notice sink that record what they receive. Each records the thread of every call
// (ThreadCheck, fakes.h).

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fakes.h"
#include "qi/common/expected.h"
#include "qi/controllers/about_controller.h"
#include "qi/controllers/log_controller.h"
#include "qi/controllers/notice.h"
#include "qi/controllers/shell_controller.h"
#include "qi/services/about_service.h"
#include "qi/services/busy.h"
#include "qi/services/file_service.h"
#include "qi/services/log_service.h"
#include "qi/services/operation.h"
#include "qi/services/restart_service.h"
#include "qi/services/settings_service.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {

// One operation the test completes: its generation, guard and completion.
template <typename T>
class Pending {
 public:
  void Take(std::uint64_t generation, services::BusyGuard busy, services::Completion<T> done) {
    call_ = Call{.generation = generation, .busy = std::move(busy), .done = std::move(done)};
    ++calls_;
  }
  [[nodiscard]] services::Ticket Ticket() {
    return services::Ticket([this] { ++cancels_; });
  }
  // Posts `result` as the service would; false when nothing is pending.
  bool Complete(test_support::ManualDispatcher& dispatcher, Result<T> result) {
    std::optional<Call> call = std::exchange(call_, std::nullopt);
    if (!call) {
      return false;
    }
    dispatcher.Post(L"mock result",
                    [taken = std::move(*call), outcome = std::move(result)]() mutable {
                      taken.busy.Release();
                      taken.done(taken.generation, std::move(outcome));
                    });
    return true;
  }
  [[nodiscard]] bool pending() const noexcept { return call_.has_value(); }
  [[nodiscard]] bool raises_busy() const noexcept { return call_ && call_->busy.raises_busy(); }
  [[nodiscard]] int calls() const noexcept { return calls_; }
  [[nodiscard]] int cancels() const noexcept { return cancels_; }

 private:
  struct Call {
    std::uint64_t generation = 0;
    services::BusyGuard busy;
    services::Completion<T> done;
  };
  std::optional<Call> call_;
  int calls_ = 0;
  int cancels_ = 0;
};

class FakeSettingsService final : public services::SettingsService {
 public:
  FakeSettingsService(ThreadCheck& check, services::ThemeChoice theme)
      : check_(&check), theme_(theme) {}

  [[nodiscard]] services::ThemeChoice theme() const override { return theme_; }
  void SaveTheme(services::ThemeChoice theme) override {
    check_->Check("SaveTheme");
    if (std::exchange(fail_next_save_, false)) {
      throw std::bad_alloc();
    }
    saved_.push_back(theme);
  }
  [[nodiscard]] services::ProcessesViewChoice processes_view() const override { return view_; }
  void SaveProcessesView(const services::ProcessesViewChoice& choice) override {
    check_->Check("SaveProcessesView");
    if (std::exchange(fail_next_save_, false)) {
      throw std::bad_alloc();
    }
    view_ = choice;
    ++view_saves_;
  }
  [[nodiscard]] services::SignatureOptions signature_options() const override {
    return signatures_;
  }
  void SaveSignatureOptions(const services::SignatureOptions& options) override {
    check_->Check("SaveSignatureOptions");
    if (std::exchange(fail_next_save_, false)) {
      throw std::bad_alloc();
    }
    signatures_ = options;
  }
  [[nodiscard]] services::NetworkViewChoice network_view() const override { return network_; }
  void SaveResolve(bool resolve) override {
    check_->Check("SaveResolve");
    network_.resolve = resolve;
  }
  void SaveNetworkColumns(const snapshot::NetworkLayout& columns,
                          const std::optional<services::NetworkOrder>& order) override {
    check_->Check("SaveNetworkColumns");
    network_.columns = columns;
    network_.order = order;
  }
  void set_signature_options(const services::SignatureOptions& options) { signatures_ = options; }
  void set_processes_view(const services::ProcessesViewChoice& choice) { view_ = choice; }
  // How often SaveProcessesView saved; processes_view() is the last choice.
  [[nodiscard]] int view_saves() const noexcept { return view_saves_; }
  // The next save throws std::bad_alloc, as a failed submission can.
  void FailNextSave() noexcept { fail_next_save_ = true; }
  services::Ticket Flush(std::uint64_t generation, services::BusyGuard busy,
                         services::Completion<void> done) override {
    check_->Check("Flush");
    flush_.Take(generation, std::move(busy), std::move(done));
    return flush_.Ticket();
  }
  void WatchSaves(std::uint64_t generation,
                  services::Updates<services::SaveState> updates) override {
    check_->Check("WatchSaves");
    saves_generation_ = generation;
    saves_ = std::make_shared<services::Updates<services::SaveState>>(std::move(updates));
  }
  void StopWatchingSaves() override {
    check_->Check("StopWatchingSaves");
    ++saves_stops_;
  }
  // Posts `state` to the watch as the service does, one posted before a stop included.
  void PostSave(test_support::ManualDispatcher& dispatcher, const services::SaveState& state) {
    dispatcher.Post(L"mock result",
                    [updates = saves_, posted = std::make_shared<const services::SaveState>(state),
                     generation = saves_generation_] { (*updates)(generation, *posted); });
  }
  [[nodiscard]] int saves_stops() const noexcept { return saves_stops_; }
  services::Ticket ReadAppMode(std::uint64_t generation, services::BusyGuard background,
                               services::Completion<bool> done) override {
    check_->Check("ReadAppMode");
    app_mode_.Take(generation, std::move(background), std::move(done));
    return app_mode_.Ticket();
  }

  [[nodiscard]] Pending<bool>& app_mode() noexcept { return app_mode_; }
  [[nodiscard]] Pending<void>& flush() noexcept { return flush_; }
  [[nodiscard]] const std::vector<services::ThemeChoice>& saved() const noexcept { return saved_; }

 private:
  ThreadCheck* check_;
  services::ThemeChoice theme_;
  std::vector<services::ThemeChoice> saved_;
  services::NetworkViewChoice network_;
  services::SignatureOptions signatures_;
  services::ProcessesViewChoice view_;
  int view_saves_ = 0;
  bool fail_next_save_ = false;
  Pending<bool> app_mode_;
  Pending<void> flush_;
  std::shared_ptr<services::Updates<services::SaveState>> saves_;
  std::uint64_t saves_generation_ = 0;
  int saves_stops_ = 0;
};

// Records the paths it was asked to show.
class FakeFileService final : public services::FileService {
 public:
  explicit FakeFileService(ThreadCheck& check) : check_(&check) {}
  services::Ticket OpenFileLocation(std::wstring path, std::uint64_t generation,
                                    services::BusyGuard busy,
                                    services::Completion<void> done) override {
    check_->Check("OpenFileLocation");
    paths_.push_back(std::move(path));
    location_.Take(generation, std::move(busy), std::move(done));
    return location_.Ticket();
  }
  [[nodiscard]] Pending<void>& location() noexcept { return location_; }
  [[nodiscard]] const std::vector<std::wstring>& paths() const noexcept { return paths_; }

 private:
  ThreadCheck* check_;
  Pending<void> location_;
  std::vector<std::wstring> paths_;
};

class FakeRestartService final : public services::RestartService {
 public:
  explicit FakeRestartService(ThreadCheck& check) : check_(&check) {}
  services::Ticket Restart(std::uint64_t generation, services::BusyGuard busy,
                           services::Completion<void> done) override {
    check_->Check("Restart");
    restart_.Take(generation, std::move(busy), std::move(done));
    return restart_.Ticket();
  }
  [[nodiscard]] Pending<void>& restart() noexcept { return restart_; }

 private:
  ThreadCheck* check_;
  Pending<void> restart_;
};

class FakeLogService final : public services::LogService {
 public:
  FakeLogService(ThreadCheck& check, test_support::ManualDispatcher& dispatcher)
      : check_(&check), dispatcher_(&dispatcher) {}

  services::Ticket ReadRecentLines(std::uint64_t generation, services::BusyGuard busy,
                                   services::Completion<services::LogLines> done) override {
    check_->Check("ReadRecentLines");
    lines_.Take(generation, std::move(busy), std::move(done));
    return lines_.Ticket();
  }
  void WatchWarnings(std::uint64_t generation,
                     services::Updates<services::Warnings> updates) override {
    check_->Check("WatchWarnings");
    watch_generation_ = generation;
    updates_ = std::make_shared<services::Updates<services::Warnings>>(std::move(updates));
  }
  void StopWatchingWarnings() override {
    check_->Check("StopWatchingWarnings");
    updates_.reset();
    ++stops_;
  }
  void ResetWarnings() override {
    check_->Check("ResetWarnings");
    ++resets_;
  }
  [[nodiscard]] std::optional<std::wstring> log_file() const override { return log_file_; }
  services::Ticket SetDebugLogFile(
      bool attach, std::uint64_t generation, services::BusyGuard busy,
      services::Completion<std::optional<std::wstring>> done) override {
    check_->Check("SetDebugLogFile");
    attach_ = attach;
    switch_.Take(generation, std::move(busy), std::move(done));
    return switch_.Ticket();
  }
  services::Ticket OpenLogFolder(std::uint64_t generation, services::BusyGuard busy,
                                 services::Completion<void> done) override {
    check_->Check("OpenLogFolder");
    folder_.Take(generation, std::move(busy), std::move(done));
    return folder_.Ticket();
  }
  services::Ticket SaveDiagnostics(std::uint64_t generation, services::BusyGuard busy,
                                   services::Completion<std::wstring> done) override {
    check_->Check("SaveDiagnostics");
    save_.Take(generation, std::move(busy), std::move(done));
    return save_.Ticket();
  }

  // Posts a warning count to the watch, as the service's listener does.
  void Warn(std::uint64_t count) {
    if (updates_) {
      dispatcher_->Post(L"mock result",
                        [updates = updates_, count, generation = watch_generation_] {
                          (*updates)(generation, services::Warnings{.count = count});
                        });
    }
  }
  void set_log_file(std::optional<std::wstring> file) { log_file_ = std::move(file); }

  [[nodiscard]] Pending<services::LogLines>& lines() noexcept { return lines_; }
  [[nodiscard]] Pending<std::optional<std::wstring>>& log_file_switch() noexcept { return switch_; }
  [[nodiscard]] Pending<void>& folder() noexcept { return folder_; }
  [[nodiscard]] Pending<std::wstring>& save() noexcept { return save_; }
  [[nodiscard]] bool attach() const noexcept { return attach_; }
  [[nodiscard]] int resets() const noexcept { return resets_; }
  [[nodiscard]] int stops() const noexcept { return stops_; }

 private:
  ThreadCheck* check_;
  test_support::ManualDispatcher* dispatcher_;
  std::shared_ptr<services::Updates<services::Warnings>> updates_;
  std::uint64_t watch_generation_ = 0;
  std::optional<std::wstring> log_file_;
  Pending<services::LogLines> lines_;
  Pending<std::optional<std::wstring>> switch_;
  Pending<void> folder_;
  Pending<std::wstring> save_;
  bool attach_ = false;
  int resets_ = 0;
  int stops_ = 0;
};

class FakeAboutService final : public services::AboutService {
 public:
  explicit FakeAboutService(ThreadCheck& check) : check_(&check) {}

  services::Ticket ReadAbout(std::uint64_t generation, services::BusyGuard busy,
                             services::Completion<services::AboutLines> done) override {
    check_->Check("ReadAbout");
    facts_.Take(generation, std::move(busy), std::move(done));
    return facts_.Ticket();
  }
  services::Ticket OpenProjectPage(std::uint64_t generation, services::BusyGuard busy,
                                   services::Completion<void> done) override {
    check_->Check("OpenProjectPage");
    link_.Take(generation, std::move(busy), std::move(done));
    return link_.Ticket();
  }

  [[nodiscard]] Pending<services::AboutLines>& facts() noexcept { return facts_; }
  [[nodiscard]] Pending<void>& link() noexcept { return link_; }

 private:
  ThreadCheck* check_;
  Pending<services::AboutLines> facts_;
  Pending<void> link_;
};

class FakeShellView final : public ShellView {
 public:
  explicit FakeShellView(ThreadCheck& check) : check_(&check) {}
  void ShowShellState(const ShellState& state) override {
    check_->Check("ShowShellState");
    states_.push_back(state);
  }
  void CloseWindow() override {
    check_->Check("CloseWindow");
    ++closes_;
  }
  [[nodiscard]] const std::vector<ShellState>& states() const noexcept { return states_; }
  [[nodiscard]] int closes() const noexcept { return closes_; }

 private:
  ThreadCheck* check_;
  std::vector<ShellState> states_;
  int closes_ = 0;
};

class FakeLogView final : public LogView {
 public:
  explicit FakeLogView(ThreadCheck& check) : check_(&check) {}
  void ShowLogState(const LogState& state) override {
    check_->Check("ShowLogState");
    states_.push_back(state);
  }
  void OpenLogWindow() override {
    check_->Check("OpenLogWindow");
    ++opens_;
  }
  void ShowLogLines(const services::LogLines& lines) override {
    check_->Check("ShowLogLines");
    lines_.push_back(lines);
  }
  [[nodiscard]] const std::vector<LogState>& states() const noexcept { return states_; }
  [[nodiscard]] const std::vector<services::LogLines>& lines() const noexcept { return lines_; }
  [[nodiscard]] int opens() const noexcept { return opens_; }

 private:
  ThreadCheck* check_;
  std::vector<LogState> states_;
  std::vector<services::LogLines> lines_;
  int opens_ = 0;
};

class FakeAboutView final : public AboutView {
 public:
  explicit FakeAboutView(ThreadCheck& check) : check_(&check) {}
  void ShowAboutState(const AboutState& state) override {
    check_->Check("ShowAboutState");
    states_.push_back(state);
  }
  void OpenAbout() override {
    check_->Check("OpenAbout");
    ++opens_;
  }
  void ShowAboutFacts(const services::AboutLines& lines) override {
    check_->Check("ShowAboutFacts");
    facts_.push_back(lines);
  }
  [[nodiscard]] const std::vector<AboutState>& states() const noexcept { return states_; }
  [[nodiscard]] const std::vector<services::AboutLines>& facts() const noexcept { return facts_; }
  [[nodiscard]] int opens() const noexcept { return opens_; }

 private:
  ThreadCheck* check_;
  std::vector<AboutState> states_;
  std::vector<services::AboutLines> facts_;
  int opens_ = 0;
};

// Records every notice.
class FakeNotices final : public Notices {
 public:
  explicit FakeNotices(ThreadCheck& check) : check_(&check) {}
  void Notify(NoticeKind kind, std::wstring detail, bool warning) override {
    check_->Check("Notify");
    notices_.push_back(Notice{.kind = kind, .detail = std::move(detail), .warning = warning});
  }
  [[nodiscard]] const std::vector<Notice>& notices() const noexcept { return notices_; }

 private:
  ThreadCheck* check_;
  std::vector<Notice> notices_;
};

}  // namespace qi::controllers
