// SharedSettings while another program has the settings file open: each choice is kept, and the
// next choice, a flush, the timer or the shutdown writes it. The file is held through a handle that
// shares reading only, as a backup's.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <span>
#include <stop_token>
#include <string_view>
#include <thread>
#include <vector>

#include "qi/common/expected.h"
#include "qi/log/log.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/services/settings_service.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"
#include "qi/settings/store.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"
#include "shared_settings.h"

namespace qi::services::detail {
namespace {

using settings::ThemeSetting;

constexpr std::chrono::milliseconds kBound{30000};
constexpr std::chrono::milliseconds kPoll{5};
constexpr SaveRetries kNoRetries{.period = std::chrono::hours(1), .tries = 1};
constexpr SaveRetries kShortRetries{.period = std::chrono::milliseconds(20), .tries = 3};

class HeldSettingsTest : public ::testing::Test {
 protected:
  void Start(const SaveRetries& retries) {
    shared_ = std::make_shared<SharedSettings>(ShellContext{.workers = &workers_,
                                                            .log = &context_log_,
                                                            .store = &store_,
                                                            .program = L"mock",
                                                            .probe_report = {}},
                                               settings::Settings(), retries);
    shared_->SetSaveListener([this](const SaveState& state) {
      const std::scoped_lock lock(mutex_);
      reports_.push_back(state.error ? std::optional(state.for_the_run) : std::nullopt);
    });
    workers_.AddReleaseWork(L"settings-exit", [shared = shared_] { return shared->ExitSave(); });
    // The file as an earlier run left it.
    ASSERT_TRUE(store_.Save(settings::Settings().WithTheme(ThemeSetting::kLight)));
  }
  void Hold() {
    held_.reset(CreateFileW((folder_.path() / settings::kSettingsFileName).c_str(), GENERIC_READ,
                            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                            nullptr));
    ASSERT_TRUE(held_) << GetLastError();
  }
  void Release() { held_.reset(); }
  // Chooses `theme`; its save has ended on return.
  void Choose(ThemeSetting theme) {
    Change([theme](const settings::Settings& now) { return now.WithTheme(theme); });
  }
  void Change(const std::function<settings::Settings(const settings::Settings&)>& change) {
    shared_->Change(change);
    const auto idle = std::make_shared<std::binary_semaphore>(0);
    static_cast<void>(workers_.Submit(
        workers::Pool::kIo, L"idle", [idle](const std::stop_token& /*stop*/) { idle->release(); }));
    ASSERT_TRUE(idle->try_acquire_for(kBound));
  }
  [[nodiscard]] Result<void> Flush() { return shared_->Flush({}); }
  void Shutdown() { workers_.Shutdown(workers::Trigger::kWindowClose); }
  // The theme in the file.
  [[nodiscard]] ThemeSetting Saved() {
    return settings::SettingsStore(location_, context_log_).Load().theme();
  }
  [[nodiscard]] std::ptrdiff_t Files() const {
    return std::distance(std::filesystem::directory_iterator(folder_.path()), {});
  }
  [[nodiscard]] std::size_t Warnings() { return log_.Count(L"WARN"); }
  [[nodiscard]] int writes() const { return writes_.load(); }
  // Waits until the store was asked for `count` writes.
  [[nodiscard]] bool WaitForWrites(int count) const {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (writes_.load() < count) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      std::this_thread::sleep_for(kPoll);
    }
    return true;
  }
  // Waits until a timer with the tries' period, started now, ran `count` times.
  [[nodiscard]] bool WaitForPeriods(int count) {
    const auto ran = std::make_shared<std::counting_semaphore<>>(0);
    const workers::TimerHandle marker =
        workers_.Every(kShortRetries.period, workers::Pool::kIo, L"marker",
                       [ran](const std::stop_token& /*stop*/) { ran->release(); });
    bool all = true;
    for (int i = 0; all && i < count; ++i) {
      all = ran->try_acquire_for(kBound);
    }
    marker.Cancel();
    return all;
  }
  // What the listener got: whether a failure lasts for the run, none for a save.
  [[nodiscard]] std::vector<std::optional<bool>> Reports() {
    const std::scoped_lock lock(mutex_);
    return reports_;
  }

 private:
  test_support::ScopedTempDir folder_;
  test_support::RecordingLogSink log_;
  log::Log context_log_{{}};
  settings::PortableLocation location_{folder_.path().wstring()};
  std::atomic<int> writes_{0};
  settings::SettingsStore store_{
      location_,
      log_,
      {.write = [this](const native::HeldDirectory& folder, std::wstring_view name,
                       std::span<const std::byte> bytes) {
        Result<void> written = native::WriteFileReplacing(folder, name, bytes);
        ++writes_;
        return written;
      }}};
  std::mutex mutex_;
  std::vector<std::optional<bool>> reports_;
  wil::unique_hfile held_;
  workers::Workers workers_{{.io_threads = 1}, log_};
  std::shared_ptr<SharedSettings> shared_;
};

[[nodiscard]] std::vector<std::optional<bool>> FailedThenSaved() { return {false, std::nullopt}; }

TEST_F(HeldSettingsTest, TheNextChoiceSavesWhatAHeldFileRefused) {
  ASSERT_NO_FATAL_FAILURE(Start(kNoRetries));
  ASSERT_NO_FATAL_FAILURE(Hold());
  Choose(ThemeSetting::kDark);
  Choose(ThemeSetting::kSystem);
  Choose(ThemeSetting::kDark);
  EXPECT_EQ(Saved(), ThemeSetting::kLight);
  EXPECT_EQ(Warnings(), 1U) << "one line for three failed saves";
  EXPECT_EQ(Reports(), std::vector<std::optional<bool>>{false});
  Release();
  Change([](const settings::Settings& now) { return now.WithLogFile(true); });
  EXPECT_EQ(Saved(), ThemeSetting::kDark) << "the theme of the failed save";
  EXPECT_EQ(Reports(), FailedThenSaved());

  ASSERT_NO_FATAL_FAILURE(Hold());
  Choose(ThemeSetting::kSystem);
  EXPECT_EQ(Warnings(), 2U) << "a new failure after a save has its own line";
}

TEST_F(HeldSettingsTest, EachFlushFailsUntilTheFileIsFree) {
  ASSERT_NO_FATAL_FAILURE(Start(kNoRetries));
  ASSERT_NO_FATAL_FAILURE(Hold());
  Choose(ThemeSetting::kDark);
  for (int i = 0; i < 2; ++i) {
    const Result<void> flushed = Flush();
    ASSERT_FALSE(flushed);
    EXPECT_EQ(flushed.error().code(), std::uint32_t{ERROR_SHARING_VIOLATION});
    EXPECT_TRUE(flushed.error().ToString().contains(L"another program has the file open"));
  }
  EXPECT_EQ(Warnings(), 1U);
  Release();
  EXPECT_TRUE(Flush());
  EXPECT_EQ(Saved(), ThemeSetting::kDark);
  EXPECT_EQ(Reports(), FailedThenSaved());
}

TEST_F(HeldSettingsTest, TheTimerSavesOnceTheFileIsFree) {
  ASSERT_NO_FATAL_FAILURE(Start({.period = kShortRetries.period, .tries = 10000}));
  ASSERT_NO_FATAL_FAILURE(Hold());
  Choose(ThemeSetting::kDark);
  ASSERT_TRUE(WaitForWrites(writes() + 1)) << "a try while the file is held";
  Release();
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (Reports().size() < 2 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  EXPECT_EQ(Reports(), FailedThenSaved());
  EXPECT_EQ(Saved(), ThemeSetting::kDark);
  EXPECT_EQ(Warnings(), 1U);
}

TEST_F(HeldSettingsTest, TheTriesEnd) {
  ASSERT_NO_FATAL_FAILURE(Start(kShortRetries));
  ASSERT_NO_FATAL_FAILURE(Hold());
  const int before = writes();
  Choose(ThemeSetting::kDark);
  const int all = before + 1 + kShortRetries.tries;
  ASSERT_TRUE(WaitForWrites(all));
  EXPECT_TRUE(WaitForPeriods(3));
  EXPECT_EQ(writes(), all) << "nothing wakes the program after the last try";
  EXPECT_EQ(Warnings(), 1U);
}

TEST_F(HeldSettingsTest, TheExitSavesWhatAHeldFileRefused) {
  ASSERT_NO_FATAL_FAILURE(Start(kNoRetries));
  ASSERT_NO_FATAL_FAILURE(Hold());
  Choose(ThemeSetting::kDark);
  Release();
  Shutdown();
  EXPECT_EQ(Saved(), ThemeSetting::kDark);
}

TEST_F(HeldSettingsTest, AnExitWithTheFileHeldLeavesItWhole) {
  ASSERT_NO_FATAL_FAILURE(Start(kNoRetries));
  ASSERT_NO_FATAL_FAILURE(Hold());
  const int before = writes();
  Choose(ThemeSetting::kDark);
  Shutdown();
  EXPECT_EQ(writes(), before + 2) << "the choice's save and one at the exit";
  EXPECT_EQ(Saved(), ThemeSetting::kLight);
  EXPECT_EQ(Files(), 1) << "no temporary file stays";
  EXPECT_EQ(Warnings(), 1U);
}

// A server that stops answering during the save at the exit: the shutdown keeps its bound, the file
// stays whole, and the save ends by itself with the store, its location and its log destroyed.
TEST(ExitSaveTest, ASaveThatDoesNotEndIsLeftBehindAndTheFileStaysWhole) {
  struct Gate {
    std::atomic<bool> held{false};
    std::binary_semaphore entered{0};
    std::binary_semaphore open{0};
  };
  constexpr std::chrono::milliseconds kJoin{1000};
  const test_support::ScopedTempDir folder;
  const auto gate = std::make_shared<Gate>();
  {
    test_support::RecordingLogSink log;
    log::Log context_log({});
    const settings::PortableLocation location(folder.path().wstring());
    settings::SettingsStore store(
        location, log,
        {.write = [gate](const native::HeldDirectory& held, std::wstring_view name,
                         std::span<const std::byte> bytes) -> Result<void> {
          if (gate->held.load()) {
            gate->entered.release();
            gate->open.acquire();
          }
          return native::WriteFileReplacing(held, name, bytes);
        }});
    ASSERT_TRUE(store.Save(settings::Settings().WithTheme(ThemeSetting::kLight)));
    workers::Workers workers({.join_bound = kJoin}, log);
    const auto shared = std::make_shared<SharedSettings>(ShellContext{.workers = &workers,
                                                                      .log = &context_log,
                                                                      .store = &store,
                                                                      .program = L"mock",
                                                                      .probe_report = {}},
                                                         settings::Settings(), kNoRetries);
    {
      // The choice's own save fails, which leaves it to the exit.
      const wil::unique_hfile reader(
          CreateFileW((folder.path() / settings::kSettingsFileName).c_str(), GENERIC_READ,
                      FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
      ASSERT_TRUE(reader);
      shared->Change(
          [](const settings::Settings& now) { return now.WithTheme(ThemeSetting::kDark); });
      EXPECT_FALSE(shared->Flush({}));
    }
    gate->held.store(true);
    workers.AddReleaseWork(L"settings-exit", [shared] { return shared->ExitSave(); });
    const auto start = std::chrono::steady_clock::now();
    workers.Shutdown(workers::Trigger::kWindowClose);
    EXPECT_LT(std::chrono::steady_clock::now() - start, kBound);
    ASSERT_TRUE(gate->entered.try_acquire_for(kBound));
    EXPECT_EQ(log.Count(L"INFO shutdown: qi-settings-exit still running"), 1U);
    EXPECT_EQ(settings::SettingsStore(location, log).Load().theme(), ThemeSetting::kLight);
  }
  gate->open.release();
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  test_support::RecordingLogSink log;
  const settings::PortableLocation location(folder.path().wstring());
  EXPECT_EQ(settings::SettingsStore(location, log).Load().theme(), ThemeSetting::kDark);
}

}  // namespace
}  // namespace qi::services::detail
