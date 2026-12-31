// The shell services on Workers with a ManualDispatcher, a real Log and a fake launcher whose calls
// a test can hold open.

#pragma once

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/log/log.h"
#include "qi/native/symbols.h"
#include "qi/services/busy.h"
#include "qi/services/launcher.h"
#include "qi/services/operation.h"
#include "qi/services/shell_services.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"
#include "qi/settings/store.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"

namespace qi::services {

inline constexpr std::chrono::milliseconds kBound{30000};
inline constexpr std::chrono::milliseconds kPoll{10};
inline constexpr std::chrono::milliseconds kMockBound{
    200};  // For an elevated instance that never shows.
inline constexpr std::uint64_t kGeneration = 7;
inline constexpr std::uint32_t kErrorPathNotFound = 3;
// The symbols line of About for the Harness's mock engine facts.
inline constexpr std::wstring_view kSymbolsLine =
    L"Symbols: dbghelp.dll 1.2.3.4, msdia140.dll 9.1.2.3 in C:\\mock";

// Records every target it is asked to open, and every file it is asked to show.
class FakeLauncher final : public Launcher {
 public:
  // Held by HoldCalls, not before ReleaseCall.
  [[nodiscard]] Result<void> Open(const std::wstring& target) override {
    WaitWhileHeld();
    const std::scoped_lock lock(mutex_);
    opened_.push_back(target);
    return {};
  }
  // Fails as the test set (Answer). Held by HoldCalls, not before ReleaseCall.
  [[nodiscard]] Result<void> ShowInFolder(const std::wstring& path) override {
    WaitWhileHeld();
    const std::scoped_lock lock(mutex_);
    shown_.push_back(path);
    return error_ ? Result<void>(std::unexpected(*error_)) : Result<void>();
  }
  [[nodiscard]] std::vector<std::wstring> shown() {
    const std::scoped_lock lock(mutex_);
    return shown_;
  }
  // Records the arguments and answers as the test set: an error, or a process that is null or the
  // given handle, which stays the test's. Held by HoldCalls, not before ReleaseCall.
  [[nodiscard]] Result<OwnedProcess> RunElevated(const std::wstring& /*program*/,
                                                 const std::wstring& arguments) override {
    WaitWhileHeld();
    const std::scoped_lock lock(mutex_);
    elevated_.push_back(arguments);
    if (error_) {
      return std::unexpected(*error_);
    }
    return OwnedProcess(process_, [](void* /*process*/) {});
  }
  void HoldCalls() noexcept { held_ = true; }
  // Whether a held call began within `bound`.
  [[nodiscard]] bool WaitCalled(std::chrono::milliseconds bound) {
    return called_.try_acquire_for(bound);
  }
  void ReleaseCall() { released_.release(); }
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
  void WaitWhileHeld() {
    if (held_) {
      called_.release();
      released_.acquire();
    }
  }

  std::mutex mutex_;
  std::vector<std::wstring> opened_;
  std::vector<std::wstring> shown_;
  std::vector<std::wstring> elevated_;
  std::optional<Error> error_;
  void* process_ = nullptr;
  std::atomic<bool> held_{false};
  std::binary_semaphore called_{0};
  std::binary_semaphore released_{0};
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
// (or none) and the symbol downloader and engine given (or none); shut down before the services
// are destroyed.
class Harness {
 public:
  explicit Harness(bool with_folder = true, enrich::SymbolDownloader* downloader = nullptr,
                   enrich::SymbolEngine* engine = nullptr, const workers::Config& config = {})
      : log_({}),
        workers_(config, log_),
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
                                   .symbols = &symbols_,
                                   .downloader = downloader,
                                   .engine = engine,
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

  test_support::ManualDispatcher& dispatcher() { return dispatcher_; }

 private:
  test_support::ScopedTempDir folder_;
  log::Log log_;
  test_support::ManualDispatcher dispatcher_;
  workers::Workers workers_;
  std::shared_ptr<FakeLauncher> launcher_ = std::make_shared<FakeLauncher>();
  std::unique_ptr<settings::SettingsLocation> location_;
  std::unique_ptr<settings::SettingsStore> store_;
  std::shared_ptr<ActivityCounts> counts_ = std::make_shared<ActivityCounts>(1);
  native::SymbolEngineInfo symbols_{
      .folder = L"C:\\mock", .dbghelp_version = L"1.2.3.4", .msdia_version = L"9.1.2.3"};
  ShellServices services_;
};

}  // namespace qi::services
