// SharedSettings::Flush against a store that saves, one that is disabled by a folder in the
// settings file's place, and a write that fails for a while. Each case runs with the queued save
// before the flush and after it: the I/O pool has one thread, which the test can hold. Then the
// save at the shutdown, and the save after one that threw.

#include "shared_settings.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <new>
#include <semaphore>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/log/log.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"
#include "qi/settings/store.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

using settings::ThemeSetting;

constexpr std::chrono::milliseconds kBound{30000};

enum class First : std::uint8_t { kSave, kFlush };

class SharedSettingsTest : public ::testing::TestWithParam<First> {
 public:
  SharedSettingsTest() = default;
  SharedSettingsTest(const SharedSettingsTest&) = delete;
  SharedSettingsTest& operator=(const SharedSettingsTest&) = delete;
  SharedSettingsTest(SharedSettingsTest&&) = delete;
  SharedSettingsTest& operator=(SharedSettingsTest&&) = delete;
  ~SharedSettingsTest() override { pool_.release(); }

 protected:
  [[nodiscard]] std::filesystem::path file() const {
    return folder_.path() / settings::kSettingsFileName;
  }
  // The theme in the settings file.
  [[nodiscard]] ThemeSetting Saved() {
    return settings::SettingsStore(location_, log_).Load().theme();
  }
  [[nodiscard]] static Result<void> Flush(SharedSettings& shared) { return shared.Flush({}); }
  [[nodiscard]] Result<void> Flush() { return Flush(*shared_); }

  // Chooses `theme`, then flushes. The save the choice queued runs first or last, as the test's
  // parameter says, and has ended on return.
  [[nodiscard]] Result<void> ChooseAndFlush(ThemeSetting theme) {
    const bool flush_first = GetParam() == First::kFlush;
    if (flush_first) {
      workers_.Submit(workers::Pool::kIo, L"hold",
                      [this](const std::stop_token& /*stop*/) { pool_.acquire(); });
    }
    shared_->Change([theme](const settings::Settings& now) { return now.WithTheme(theme); });
    if (!flush_first) {
      WaitForSaves();
    }
    Result<void> flushed = Flush();
    if (flush_first) {
      pool_.release();
      WaitForSaves();
    }
    return flushed;
  }

  // Whether the store's writes fail.
  void SetDiskFull(bool full) { disk_full_ = full; }

 private:
  void WaitForSaves() {
    const auto idle = std::make_shared<std::binary_semaphore>(0);
    workers_.Submit(workers::Pool::kIo, L"idle",
                    [idle](const std::stop_token& /*stop*/) { idle->release(); });
    EXPECT_TRUE(idle->try_acquire_for(kBound));
  }

  std::atomic_bool disk_full_ = false;
  test_support::ScopedTempDir folder_;
  log::Log log_{{}};
  settings::PortableLocation location_{folder_.path().wstring()};
  settings::SettingsStore store_{
      location_,
      log_,
      {.write = [this](const native::HeldDirectory& folder, std::wstring_view name,
                       std::span<const std::byte> bytes) {
        constexpr std::uint32_t kErrorDiskFull = 112;
        return disk_full_ ? std::unexpected(Error::Win32(kErrorDiskFull, L"mock write"))
                          : native::WriteFileReplacing(folder, name, bytes);
      }}};
  std::counting_semaphore<> pool_{0};  // Ends the task that holds the pool's one thread.
  workers::Workers workers_{{.io_threads = 1}, log_};
  std::shared_ptr<SharedSettings> shared_ =
      std::make_shared<SharedSettings>(ShellContext{.workers = &workers_,
                                                    .log = &log_,
                                                    .store = &store_,
                                                    .program = L"mock",
                                                    .probe_report = {}},
                                       settings::Settings());
};

TEST_P(SharedSettingsTest, AFlushWritesOnlyAnUnsavedChoice) {
  EXPECT_TRUE(Flush());
  EXPECT_FALSE(std::filesystem::exists(file())) << "nothing chosen since the load";
  EXPECT_TRUE(ChooseAndFlush(ThemeSetting::kDark));
  EXPECT_EQ(Saved(), ThemeSetting::kDark);
  std::filesystem::remove(file());
  EXPECT_TRUE(Flush());
  EXPECT_FALSE(std::filesystem::exists(file())) << "nothing chosen since the save";
}

// A folder in the file's place disables saving at the first write.
TEST_P(SharedSettingsTest, AChoiceThatCannotBeSavedFailsOneFlush) {
  std::filesystem::create_directory(file());
  EXPECT_TRUE(Flush()) << "nothing to save";
  EXPECT_FALSE(ChooseAndFlush(ThemeSetting::kDark));
  EXPECT_TRUE(Flush()) << "reported once";
  EXPECT_FALSE(ChooseAndFlush(ThemeSetting::kLight)) << "another choice, with saving disabled";
  EXPECT_TRUE(Flush());
}

// A full disk fails the write and leaves saving enabled.
TEST_P(SharedSettingsTest, AFlushSavesAChoiceAnEarlierWriteDidNot) {
  SetDiskFull(true);
  EXPECT_FALSE(ChooseAndFlush(ThemeSetting::kDark));
  EXPECT_FALSE(Flush()) << "still not saved";
  SetDiskFull(false);
  EXPECT_TRUE(Flush());
  EXPECT_EQ(Saved(), ThemeSetting::kDark);
}

INSTANTIATE_TEST_SUITE_P(Order, SharedSettingsTest, ::testing::Values(First::kSave, First::kFlush),
                         [](const ::testing::TestParamInfo<First>& order) {
                           return order.param == First::kSave ? "SaveFirst" : "FlushFirst";
                         });

[[nodiscard]] settings::Settings Dark(const settings::Settings& now) {
  return now.WithTheme(ThemeSetting::kDark);
}

// Holds `workers`' I/O threads, `count` of them, until the shutdown cancels.
[[nodiscard]] bool HoldUntilStop(workers::Workers& workers, std::size_t count) {
  const auto held = std::make_shared<std::counting_semaphore<>>(0);
  for (std::size_t i = 0; i < count; ++i) {
    static_cast<void>(
        workers.Submit(workers::Pool::kIo, L"hold", [held](const std::stop_token& stop) {
          held->release();
          while (!stop.stop_requested()) {
            std::this_thread::yield();
          }
        }));
  }
  for (std::size_t i = 0; i < count; ++i) {
    if (!held->try_acquire_for(kBound)) {
      return false;
    }
  }
  return true;
}

// A choice made while every I/O thread is busy, then the shutdown: its save is still queued.
TEST(SharedSettingsShutdownTest, AQueuedSaveIsWritten) {
  const test_support::ScopedTempDir folder;
  log::Log log({});
  const settings::PortableLocation location(folder.path().wstring());
  settings::SettingsStore store(location, log);
  {
    workers::Workers workers({}, log);
    ASSERT_TRUE(HoldUntilStop(workers, workers::Config{}.io_threads));
    const auto shared = std::make_shared<SharedSettings>(ShellContext{.workers = &workers,
                                                                      .log = &log,
                                                                      .store = &store,
                                                                      .program = L"mock",
                                                                      .probe_report = {}},
                                                         settings::Settings());
    shared->Change(Dark);
    EXPECT_FALSE(std::filesystem::exists(folder.path() / settings::kSettingsFileName));
    workers.Shutdown(workers::Trigger::kRunEnd);
  }
  EXPECT_EQ(settings::SettingsStore(location, log).Load().theme(), ThemeSetting::kDark);
}

// A worker that makes its choice once the shutdown refuses new tasks (the debug log file switched
// on as the window closes) saves it itself.
TEST(SharedSettingsShutdownTest, AChoiceOfAWorkerAfterTheStopIsWritten) {
  const test_support::ScopedTempDir folder;
  log::Log log({});
  const settings::PortableLocation location(folder.path().wstring());
  settings::SettingsStore store(location, log);
  {
    workers::Workers workers({}, log);
    const auto shared = std::make_shared<SharedSettings>(ShellContext{.workers = &workers,
                                                                      .log = &log,
                                                                      .store = &store,
                                                                      .program = L"mock",
                                                                      .probe_report = {}},
                                                         settings::Settings());
    const auto started = std::make_shared<std::binary_semaphore>(0);
    static_cast<void>(workers.Submit(workers::Pool::kIo, L"mock switch",
                                     [shared, started](const std::stop_token& stop) {
                                       started->release();
                                       while (!stop.stop_requested()) {
                                         std::this_thread::yield();
                                       }
                                       shared->ChangeOnWorker(Dark);
                                     }));
    ASSERT_TRUE(started->try_acquire_for(kBound));
    workers.Shutdown(workers::Trigger::kRunEnd);
  }
  EXPECT_EQ(settings::SettingsStore(location, log).Load().theme(), ThemeSetting::kDark);
}

// A portable location whose first hold for a write throws, as an allocation that fails does.
class ThrowingLocation final : public settings::SettingsLocation {
 public:
  explicit ThrowingLocation(const std::wstring& folder) : location_(folder) {}
  [[nodiscard]] const std::wstring& folder() const noexcept override { return location_.folder(); }
  [[nodiscard]] bool portable() const noexcept override { return true; }
  [[nodiscard]] Result<native::HeldDirectory> Hold(settings::Create create) const override {
    if (create == settings::Create::kIfMissing && !thrown_.exchange(true)) {
      throw std::bad_alloc();
    }
    return location_.Hold(create);
  }
  [[nodiscard]] std::unique_ptr<settings::SettingsLocation> Clone() const override {
    return location_.Clone();
  }

 private:
  settings::PortableLocation location_;
  mutable std::atomic<bool> thrown_{false};
};

TEST(SharedSettingsThrowTest, AChoiceAfterASaveThatThrewIsWritten) {
  const test_support::ScopedTempDir folder;
  log::Log log({});
  const ThrowingLocation location(folder.path().wstring());
  settings::SettingsStore store(location, log);
  {
    workers::Workers workers({.io_threads = 1}, log);
    const auto shared = std::make_shared<SharedSettings>(ShellContext{.workers = &workers,
                                                                      .log = &log,
                                                                      .store = &store,
                                                                      .program = L"mock",
                                                                      .probe_report = {}},
                                                         settings::Settings());
    shared->Change(Dark);
    // On the pool's one thread, so it runs once the save has thrown.
    std::binary_semaphore thrown(0);
    static_cast<void>(
        workers.Submit(workers::Pool::kIo, L"idle",
                       [&thrown](const std::stop_token& /*stop*/) { thrown.release(); }));
    ASSERT_TRUE(thrown.try_acquire_for(kBound));
    EXPECT_FALSE(std::filesystem::exists(folder.path() / settings::kSettingsFileName));
    shared->Change([](const settings::Settings& now) { return now.WithLogFile(true); });
    workers.Shutdown(workers::Trigger::kRunEnd);
  }
  const settings::Settings saved = settings::SettingsStore(location, log).Load();
  EXPECT_TRUE(saved.log_file());
  EXPECT_EQ(saved.theme(), ThemeSetting::kDark) << "the choice whose save threw";
}

}  // namespace
}  // namespace qi::services::detail
