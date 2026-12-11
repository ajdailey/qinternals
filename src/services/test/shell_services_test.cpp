// The shell services on Workers with a ManualDispatcher and a real Log: recent lines, the
// warning watch, the debug log file and its setting, Open Log Folder through a fake launcher,
// the diagnostics zip, the theme setting, About and the app mode.

#include "qi/services/shell_services.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/log/log.h"
#include "qi/native/folders.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"
#include "qi/settings/store.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using std::chrono::milliseconds;
using test_support::ManualDispatcher;
using test_support::ScopedTempDir;

constexpr milliseconds kBound{30000};
constexpr milliseconds kPoll{10};
constexpr milliseconds kMockBound{200};  // For an elevated instance that never shows.
constexpr std::uint64_t kGeneration = 7;
constexpr std::uint32_t kErrorPathNotFound = 3;

// Records every target it is asked to open.
class FakeLauncher final : public Launcher {
 public:
  [[nodiscard]] Result<void> Open(const std::wstring& target) override {
    const std::scoped_lock lock(mutex_);
    opened_.push_back(target);
    return {};
  }
  // Records the arguments and answers as the test set: an error, or a process that is null or the
  // given handle, which stays the test's. Held by HoldPrompt, not before AnswerPrompt.
  [[nodiscard]] Result<OwnedProcess> RunElevated(const std::wstring& /*program*/,
                                                 const std::wstring& arguments) override {
    if (held_) {
      prompted_.release();
      answered_.acquire();
    }
    const std::scoped_lock lock(mutex_);
    elevated_.push_back(arguments);
    if (error_) {
      return std::unexpected(*error_);
    }
    return OwnedProcess(process_, [](void* /*process*/) {});
  }
  void HoldPrompt() noexcept { held_ = true; }
  // Whether a prompt opened within `bound`.
  [[nodiscard]] bool WaitPrompted(milliseconds bound) { return prompted_.try_acquire_for(bound); }
  void AnswerPrompt() { answered_.release(); }
  void Answer(std::optional<Error> error, void* process) {
    const std::scoped_lock lock(mutex_);
    error_ = std::move(error);
    process_ = process;
  }
  [[nodiscard]] std::vector<std::wstring> opened() {
    const std::scoped_lock lock(mutex_);
    return opened_;
  }
  [[nodiscard]] std::vector<std::wstring> elevated() {
    const std::scoped_lock lock(mutex_);
    return elevated_;
  }

 private:
  std::mutex mutex_;
  std::vector<std::wstring> opened_;
  std::vector<std::wstring> elevated_;
  std::optional<Error> error_;
  void* process_ = nullptr;
  std::atomic<bool> held_{false};
  std::binary_semaphore prompted_{0};
  std::binary_semaphore answered_{0};
};

// What a completion received.
template <typename T>
struct Received {
  int calls = 0;
  std::uint64_t generation = 0;
  std::optional<Result<T>> result;
  std::size_t busy_at_completion = 0;
};

// The error code of a failed result; 0 when there is none or it succeeded.
template <typename T>
[[nodiscard]] std::uint32_t ErrorCode(const std::optional<Result<T>>& result) {
  return result && !*result ? result->error().code() : 0;
}

// Log, Workers with the log writer, the services over a portable location in a temporary folder
// (or none), shut down before the services are destroyed.
class Harness {
 public:
  explicit Harness(bool with_folder = true)
      : log_({}),
        workers_({}, log_),
        location_(with_folder
                      ? std::make_unique<settings::PortableLocation>(folder_.path().wstring())
                      : nullptr),
        store_(location_ ? std::make_unique<settings::SettingsStore>(*location_, log_) : nullptr) {
    static_cast<void>(workers_.DedicatedUntilRelease(
        L"log", [this](const std::stop_token& stop) { log_.RunWriter(stop); }));
    workers_.AddShutdownStep(workers::Phase::kRelease, L"log", [this] { log_.Close(); });
    log_.DiscardPending();
    services_ = MakeShellServices({.workers = &workers_,
                                   .dispatcher = &dispatcher_,
                                   .log = &log_,
                                   .launcher = launcher_,
                                   .location = location_.get(),
                                   .store = store_.get(),
                                   .program = L"qinternals",
                                   .probe_report = L"mock probe report\r\n",
                                   .arguments = {L"-d", L"mock level"},
                                   .restart_bound = kMockBound},
                                  settings::Settings());
  }
  Harness(const Harness&) = delete;
  Harness& operator=(const Harness&) = delete;
  Harness(Harness&&) = delete;
  Harness& operator=(Harness&&) = delete;
  ~Harness() { Shutdown(); }

  log::Log& log() { return log_; }
  FakeLauncher& launcher() { return *launcher_; }
  [[nodiscard]] std::shared_ptr<FakeLauncher> shared_launcher() const { return launcher_; }
  void Shutdown() { workers_.Shutdown(workers::Trigger::kRunEnd); }
  ShellServices& services() { return services_; }
  const std::filesystem::path& folder() const { return folder_.path(); }

  [[nodiscard]] BusyGuard Guard() { return ActivityCounts::Enter(counts_, 0, Busy::kBusy); }
  [[nodiscard]] std::size_t busy() const { return counts_->busy(); }

  template <typename T>
  [[nodiscard]] Completion<T> Record(Received<T>& received) {
    return [&received, counts = counts_](std::uint64_t generation, Result<T> result) {
      ++received.calls;
      received.generation = generation;
      received.result = std::move(result);
      received.busy_at_completion = counts->busy();
    };
  }

  // Drains until `received` has its completion.
  template <typename T>
  void DrainUntil(const Received<T>& received) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (received.calls == 0 && std::chrono::steady_clock::now() < deadline) {
      if (dispatcher_.WaitForPost(kPoll)) {
        static_cast<void>(dispatcher_.Drain());
      }
    }
    ASSERT_EQ(received.calls, 1);
  }

  // The settings file read back, polled until `holds` accepts it.
  template <typename Check>
  [[nodiscard]] bool SettingsReach(Check holds) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (std::chrono::steady_clock::now() < deadline) {
      settings::SettingsStore reader(*location_, log_);
      if (holds(reader.Load())) {
        return true;
      }
      std::this_thread::sleep_for(kPoll);
    }
    return false;
  }

  // The settings file as it is.
  [[nodiscard]] settings::Settings SettingsNow() {
    return settings::SettingsStore(*location_, log_).Load();
  }

  ManualDispatcher& dispatcher() { return dispatcher_; }

 private:
  ScopedTempDir folder_;
  log::Log log_;
  ManualDispatcher dispatcher_;
  workers::Workers workers_;
  std::shared_ptr<FakeLauncher> launcher_ = std::make_shared<FakeLauncher>();
  std::unique_ptr<settings::SettingsLocation> location_;
  std::unique_ptr<settings::SettingsStore> store_;
  std::shared_ptr<ActivityCounts> counts_ = std::make_shared<ActivityCounts>(1);
  ShellServices services_;
};

TEST(ShellServicesTest, RecentLinesArriveWithTheBusyCountLowered) {
  Harness harness;
  harness.log().Write(LogLevel::kInfo, L"test", L"mock line");
  Received<LogLines> received;
  static_cast<void>(harness.services().log->ReadRecentLines(kGeneration, harness.Guard(),
                                                            harness.Record(received)));
  harness.DrainUntil(received);
  ASSERT_TRUE(received.result && *received.result && **received.result);
  EXPECT_EQ(received.generation, kGeneration);
  EXPECT_EQ(received.busy_at_completion, 0U);
  const std::vector<std::wstring>& lines = ***received.result;
  ASSERT_FALSE(lines.empty());
  EXPECT_NE(lines.back().find(L"mock line"), std::wstring::npos);
}

TEST(ShellServicesTest, WarningsAreWatchedAndReset) {
  Harness harness;
  std::vector<std::uint64_t> counts;
  harness.services().log->WatchWarnings(
      kGeneration, [&counts](std::uint64_t /*generation*/, const Warnings& warnings) {
        counts.push_back(warnings.count);
      });
  ASSERT_TRUE(harness.dispatcher().WaitForPost(kBound));
  static_cast<void>(harness.dispatcher().Drain());
  harness.log().Write(LogLevel::kWarn, L"test", L"mock warning");
  ASSERT_TRUE(harness.dispatcher().WaitForPost(kBound));
  static_cast<void>(harness.dispatcher().Drain());
  harness.services().log->ResetWarnings();
  harness.log().Write(LogLevel::kError, L"test", L"mock error");
  ASSERT_TRUE(harness.dispatcher().WaitForPost(kBound));
  static_cast<void>(harness.dispatcher().Drain());
  EXPECT_EQ(counts, (std::vector<std::uint64_t>{0, 1, 1}));

  harness.services().log->StopWatchingWarnings();
  harness.log().Write(LogLevel::kWarn, L"test", L"unwatched warning");
  EXPECT_EQ(harness.dispatcher().queued(), 0U);
}

TEST(ShellServicesTest, TheDebugLogFileAttachesDetachesAndPersists) {
  Harness harness;
  Received<std::optional<std::wstring>> attached;
  static_cast<void>(harness.services().log->SetDebugLogFile(true, kGeneration, harness.Guard(),
                                                            harness.Record(attached)));
  harness.DrainUntil(attached);
  ASSERT_TRUE(attached.result && *attached.result && **attached.result);
  EXPECT_EQ(std::filesystem::path(***attached.result).filename(), L"qinternals.log");
  EXPECT_EQ(harness.services().log->log_file(), ***attached.result);
  EXPECT_TRUE(harness.SettingsReach([](const settings::Settings& s) { return s.log_file(); }));

  Received<std::optional<std::wstring>> detached;
  static_cast<void>(harness.services().log->SetDebugLogFile(false, kGeneration, harness.Guard(),
                                                            harness.Record(detached)));
  harness.DrainUntil(detached);
  ASSERT_TRUE(detached.result && *detached.result);
  EXPECT_FALSE(**detached.result);
  EXPECT_EQ(harness.busy(), 0U);
  EXPECT_TRUE(harness.SettingsReach([](const settings::Settings& s) { return !s.log_file(); }));
}

TEST(ShellServicesTest, WithoutASettingsFolderTheFileOperationsFail) {
  Harness harness(false);
  const std::uint64_t warnings = harness.log().WarningCount();
  Received<std::optional<std::wstring>> attached;
  static_cast<void>(harness.services().log->SetDebugLogFile(true, kGeneration, harness.Guard(),
                                                            harness.Record(attached)));
  harness.DrainUntil(attached);
  EXPECT_EQ(ErrorCode(attached.result), kErrorPathNotFound);

  Received<void> opened;
  static_cast<void>(
      harness.services().log->OpenLogFolder(kGeneration, harness.Guard(), harness.Record(opened)));
  harness.DrainUntil(opened);
  EXPECT_EQ(ErrorCode(opened.result), kErrorPathNotFound);

  Received<std::wstring> saved;
  static_cast<void>(
      harness.services().log->SaveDiagnostics(kGeneration, harness.Guard(), harness.Record(saved)));
  harness.DrainUntil(saved);
  EXPECT_EQ(ErrorCode(saved.result), kErrorPathNotFound);
  EXPECT_EQ(harness.log().WarningCount(), warnings + 3) << "each failure is logged";
  EXPECT_TRUE(harness.launcher().opened().empty());
  EXPECT_EQ(harness.busy(), 0U);
}

TEST(ShellServicesTest, OpenLogFolderCreatesItOwnerOnlyAndOpensIt) {
  Harness harness;
  Received<void> opened;
  static_cast<void>(
      harness.services().log->OpenLogFolder(kGeneration, harness.Guard(), harness.Record(opened)));
  harness.DrainUntil(opened);
  ASSERT_TRUE(opened.result && *opened.result);
  const std::vector<std::wstring> targets = harness.launcher().opened();
  ASSERT_EQ(targets.size(), 1U);
  EXPECT_EQ(std::filesystem::path(targets.front()).filename(), L"logs");
  const Result<bool> owner_only = native::HasOwnerOnlyAcl(targets.front());
  ASSERT_TRUE(owner_only);
  EXPECT_TRUE(*owner_only);
}

TEST(ShellServicesTest, SaveDiagnosticsWritesTheZipInTheSettingsFolder) {
  Harness harness;
  Received<std::wstring> saved;
  static_cast<void>(
      harness.services().log->SaveDiagnostics(kGeneration, harness.Guard(), harness.Record(saved)));
  harness.DrainUntil(saved);
  ASSERT_TRUE(saved.result && *saved.result);
  const std::filesystem::path zip(**saved.result);
  EXPECT_EQ(zip.extension(), L".zip");
  EXPECT_TRUE(std::filesystem::exists(zip));
  EXPECT_EQ(std::filesystem::path(zip).parent_path().filename(), harness.folder().filename());
}

TEST(ShellServicesTest, SaveThemeWritesViewTheme) {
  Harness harness;
  EXPECT_EQ(harness.services().settings->theme(), ThemeChoice::kSystem);
  harness.services().settings->SaveTheme(ThemeChoice::kLight);
  harness.services().settings->SaveTheme(ThemeChoice::kDark);
  EXPECT_EQ(harness.services().settings->theme(), ThemeChoice::kDark);
  EXPECT_TRUE(harness.SettingsReach(
      [](const settings::Settings& s) { return s.theme() == settings::ThemeSetting::kDark; }));
}

TEST(ShellServicesTest, SaveProcessesViewWritesItsKeys) {
  Harness harness;
  EXPECT_EQ(harness.services().settings->processes_view(), ProcessesViewChoice{});
  ProcessesViewChoice choice;
  choice.order = {.layout = snapshot::ProcessLayout::kFlat,
                  .column = snapshot::ProcessColumn::kCpu,
                  .direction = snapshot::SortDirection::kDescending};
  choice.show_pseudo_rows = false;
  harness.services().settings->SaveProcessesView(choice);
  EXPECT_EQ(harness.services().settings->processes_view(), choice);
  EXPECT_TRUE(harness.SettingsReach([](const settings::Settings& s) {
    return s.Value(settings::kProcessesOrderKey) == L"cpu.desc" &&
           s.Value(settings::kProcessesPseudoRowsKey) == L"false";
  }));
}

TEST(ShellServicesTest, AboutLinesAndTheProjectPage) {
  Harness harness;
  Received<AboutLines> about;
  static_cast<void>(
      harness.services().about->ReadAbout(kGeneration, harness.Guard(), harness.Record(about)));
  harness.DrainUntil(about);
  ASSERT_TRUE(about.result && *about.result && **about.result);
  ASSERT_FALSE((***about.result).empty());
  EXPECT_TRUE((***about.result).front().starts_with(L"QInternals "));

  Received<void> opened;
  static_cast<void>(harness.services().about->OpenProjectPage(kGeneration, harness.Guard(),
                                                              harness.Record(opened)));
  harness.DrainUntil(opened);
  ASSERT_TRUE(opened.result && *opened.result);
  EXPECT_EQ(harness.launcher().opened(), std::vector<std::wstring>{std::wstring(kProjectUrl)});
}

TEST(ShellServicesTest, AppModeReads) {
  Harness harness;
  Received<bool> mode;
  static_cast<void>(
      harness.services().settings->ReadAppMode(kGeneration, BusyGuard(), harness.Record(mode)));
  harness.DrainUntil(mode);
  ASSERT_TRUE(mode.result);
  EXPECT_TRUE(*mode.result);
}

// The flush's completion finds the newest choice in the file, whatever save was queued before it.
TEST(ShellServicesTest, FlushCompletesWithTheNewestSettingsWritten) {
  Harness harness;
  harness.services().settings->SaveTheme(ThemeChoice::kLight);
  harness.services().settings->SaveTheme(ThemeChoice::kDark);
  Received<void> received;
  static_cast<void>(
      harness.services().settings->Flush(kGeneration, harness.Guard(), harness.Record(received)));
  harness.DrainUntil(received);
  ASSERT_TRUE(received.result);
  EXPECT_TRUE(*received.result);
  EXPECT_EQ(received.busy_at_completion, 0U);
  EXPECT_EQ(harness.SettingsNow().theme(), settings::ThemeSetting::kDark);

  Harness without(false);
  Received<void> nothing;
  static_cast<void>(
      without.services().settings->Flush(kGeneration, without.Guard(), without.Record(nothing)));
  without.DrainUntil(nothing);
  EXPECT_TRUE(nothing.result && *nothing.result) << "no settings folder: nothing to write";
}

// A settings file that cannot be replaced fails one flush, whichever write met it: the next has
// nothing left that can be saved.
TEST(ShellServicesTest, AFailedFlushReportsItsError) {
  Harness harness;
  std::filesystem::create_directory(harness.folder() / settings::kSettingsFileName);
  const auto flush = [&harness] {
    Received<void> received;
    static_cast<void>(
        harness.services().settings->Flush(kGeneration, harness.Guard(), harness.Record(received)));
    harness.DrainUntil(received);
    return received.result && *received.result;
  };
  harness.services().settings->SaveTheme(ThemeChoice::kDark);
  EXPECT_FALSE(flush());
  EXPECT_TRUE(flush());
}

TEST(ShellServicesTest, RestartReportsWhatTheElevatedInstanceDid) {
  constexpr std::uint32_t kErrorProcessAborted = 1067;
  constexpr std::uint32_t kErrorTimeout = 1460;
  constexpr std::size_t kNameLength = 32;
  Harness harness;
  const auto restart = [&harness](std::optional<Error> error, void* process) {
    harness.launcher().Answer(std::move(error), process);
    Received<void> received;
    static_cast<void>(harness.services().restart->Restart(kGeneration, harness.Guard(),
                                                          harness.Record(received)));
    harness.DrainUntil(received);
    return ErrorCode(received.result);
  };
  const std::uint64_t warnings = harness.log().WarningCount();
  EXPECT_EQ(restart(Error::Win32(kErrorCancelled, L"mock prompt"), nullptr), kErrorCancelled);
  EXPECT_EQ(harness.log().WarningCount(), warnings + 1) << "a declined prompt is logged";
  EXPECT_EQ(restart(std::nullopt, nullptr), kErrorTimeout);
  // A signaled event stands in for a process that ended.
  const wil::unique_handle ended(CreateEventW(nullptr, TRUE, TRUE, nullptr));
  ASSERT_TRUE(ended);
  EXPECT_EQ(restart(std::nullopt, ended.get()), kErrorProcessAborted);

  const std::vector<std::wstring> elevated = harness.launcher().elevated();
  ASSERT_EQ(elevated.size(), 3U);
  const std::wstring arguments = L"-d \"mock level\" --restart-event ";
  EXPECT_TRUE(elevated.front().starts_with(arguments)) << elevated.front();
  EXPECT_EQ(elevated.front().size(), arguments.size() + kNameLength);
  EXPECT_NE(elevated.at(0), elevated.at(1)) << "each launch has an event of its own";
}

// A program that ends while the administrator prompt is open: the shutdown leaves the prompt's
// thread behind and returns, and the restart completes once, canceled. The thread ends when the
// prompt is answered, after the services and Workers are gone.
TEST(ShellServicesTest, AnOpenPromptDoesNotHoldTheShutdown) {
  std::shared_ptr<FakeLauncher> launcher;
  {
    Harness harness;
    launcher = harness.shared_launcher();
    launcher->HoldPrompt();
    const std::uint64_t warnings = harness.log().WarningCount();
    Received<void> received;
    static_cast<void>(harness.services().restart->Restart(kGeneration, harness.Guard(),
                                                          harness.Record(received)));
    ASSERT_TRUE(launcher->WaitPrompted(kBound));
    const auto start = std::chrono::steady_clock::now();
    harness.Shutdown();
    EXPECT_LT(std::chrono::steady_clock::now() - start, workers::kDefaultJoinBound);
    static_cast<void>(harness.dispatcher().Drain());
    EXPECT_EQ(received.calls, 1);
    EXPECT_EQ(ErrorCode(received.result), kErrorCancelled);
    EXPECT_EQ(harness.busy(), 0U);
    EXPECT_EQ(harness.log().WarningCount(), warnings) << "no survivor of the join";
    EXPECT_EQ(test_support::QiThreadNames(), std::vector<std::wstring>{L"qi-elevate"});
  }
  launcher->AnswerPrompt();
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  EXPECT_EQ(launcher->elevated().size(), 1U);
}

}  // namespace
}  // namespace qi::services
