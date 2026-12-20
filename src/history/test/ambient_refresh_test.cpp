// The ambient task on Workers with this system's sources: runs, history, account names, the
// release step, and destruction before the shutdown.

#include "qi/history/ambient_refresh.h"

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/native/system_info.h"
#include "qi/snapshot/process_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/snapshot/system_snapshotter.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::history {
namespace {

using std::chrono::milliseconds;
using test_support::RecordingLogSink;

constexpr milliseconds kInterval{50};
constexpr milliseconds kBound{30000};
constexpr milliseconds kThreadsBound{5000};
// Room for every run a slow test thread lets through, so samples.front() is the first run.
constexpr HistoryConfig kRoomyHistory{.capacity = 4096, .max_processes = 4096};

// Polls `done` until it returns true or `bound` passes.
template <typename Condition>
[[nodiscard]] bool WaitUntil(Condition done, milliseconds bound = kBound) {
  const auto deadline = std::chrono::steady_clock::now() + bound;
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return done();
    }
    std::this_thread::yield();
  }
  return true;
}

struct Snapshotters {
  std::unique_ptr<snapshot::ProcessSnapshotter> processes;
  std::unique_ptr<snapshot::SystemSnapshotter> system;
};

[[nodiscard]] Snapshotters SystemSources(
    snapshot::AccountLookup lookup = snapshot::NativeAccountLookup()) {
  return Snapshotters{
      .processes = std::make_unique<snapshot::ProcessSnapshotter>(
          std::make_unique<snapshot::NtProcessList>(),
          std::make_unique<snapshot::NtProcessorSource>(),
          std::make_unique<snapshot::NativeProcessOpener>(), std::move(lookup),
          std::make_unique<snapshot::UnavailableGuiResources>(),
          std::make_unique<snapshot::NativeServiceList>()),
      .system = std::make_unique<snapshot::SystemSnapshotter>(
          std::make_unique<snapshot::NtProcessorSource>(),
          std::make_unique<snapshot::NtSystemIoSource>(),
          std::make_unique<snapshot::UnavailableDiskSource>(L"mock"),
          std::make_unique<snapshot::UnavailableAdapterSource>(L"mock")),
  };
}

// This process's row in the latest snapshot has its account name.
[[nodiscard]] bool SelfNamed(const AmbientRefresh& ambient) {
  const Latest latest = ambient.latest();
  if (!latest.processes) {
    return false;
  }
  const auto& rows = latest.processes->rows;
  const auto self = std::ranges::find_if(rows, [](const snapshot::ProcessRow& row) {
    return row.key.pid == native::CurrentProcessId();
  });
  return self != rows.end() && self->user && *self->user && (*self->user)->name &&
         *(*self->user)->name;
}

TEST(AmbientRefreshTest, RunsFillTheHistoryAndTheShutdownReleasesTheHandles) {
  RecordingLogSink log;
  workers::Workers workers({}, log);
  Snapshotters sources = SystemSources();
  snapshot::ProcessSnapshotter* const processes = sources.processes.get();
  AmbientRefresh ambient(workers, log, std::move(sources.processes), std::move(sources.system),
                         kRoomyHistory);
  EXPECT_FALSE(ambient.latest().processes);
  ambient.Start(kInterval);
  // Two runs inside one clock tick read equal GetSystemTimes and leave a sample without cpu: wait
  // for what the assertions read, at least three samples and the last with cpu.
  std::shared_ptr<const SystemSlice> system;
  ASSERT_TRUE(WaitUntil([&ambient, &system] {
    system = ambient.history().System();
    return system->samples.size() >= 3 && system->samples.back().cpu.has_value();
  }));
  ASSERT_GE(system->samples.size(), 3U);
  EXPECT_FALSE(system->samples.front().cpu) << "the first run has no deltas";
  EXPECT_TRUE(system->samples.back().cpu);
  EXPECT_GT(ambient.history().tracked(), 0U);
  // The User column is on by default; its account name arrives from qi-sid.
  EXPECT_TRUE(WaitUntil([&ambient] { return SelfNamed(ambient); }));
  EXPECT_GT(processes->cached_handles(), 0U);

  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(processes->cached_handles(), 0U);
  EXPECT_TRUE(test_support::QiThreadsAfter(kThreadsBound).empty());
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  EXPECT_EQ(log.Count(L"ERROR"), 0U);
}

TEST(AmbientRefreshTest, DestroyedBeforeTheShutdownLeavesItsStateToTheTasks) {
  RecordingLogSink log;
  workers::Workers workers({}, log);
  {
    Snapshotters sources = SystemSources();
    AmbientRefresh ambient(workers, log, std::move(sources.processes), std::move(sources.system));
    ambient.SetColumns(snapshot::ColumnSet());
    ambient.Start(kInterval);
    ASSERT_TRUE(WaitUntil([&ambient] { return ambient.latest().ticks >= 1; }));
  }
  // The release step and any queued run use the shared state, not the destroyed object.
  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_TRUE(test_support::QiThreadsAfter(kThreadsBound).empty());
  EXPECT_EQ(log.Count(L"ERROR"), 0U);
}

// A process list whose Take blocks until released, counting the calls inside it at once.
struct BlockingList {
  std::counting_semaphore<> open{0};
  std::atomic<int> inside{0};
  std::atomic<int> most_inside{0};
  std::atomic<int> calls{0};
};

class BlockingProcessList final : public snapshot::ProcessList {
 public:
  explicit BlockingProcessList(std::shared_ptr<BlockingList> list) : list_(std::move(list)) {}
  [[nodiscard]] Result<snapshot::RawProcesses> Take(
      snapshot::ProcessHandleCache& /*handles*/) override {
    const int now = ++list_->inside;
    int most = list_->most_inside.load();
    while (now > most && !list_->most_inside.compare_exchange_weak(most, now)) {
    }
    ++list_->calls;
    list_->open.acquire();
    --list_->inside;
    return snapshot::RawProcesses{
        .rows = {}, .system_times = {}, .taken = std::chrono::steady_clock::now()};
  }

 private:
  std::shared_ptr<BlockingList> list_;
};

// Start while a run is inside Take: the new timer entry's runs skip until it returns, so Take
// never runs twice at once. Reverting the run lock lets the new entry enter within one interval;
// the test waits kOverlapWindow (fifty intervals) for that.
TEST(AmbientRefreshTest, ARestartDuringARunNeverOverlapsTwoRuns) {
  constexpr milliseconds kFast{10};
  constexpr milliseconds kOverlapWindow{500};
  constexpr std::ptrdiff_t kEveryRun = 1000;
  auto list = std::make_shared<BlockingList>();
  RecordingLogSink log;
  workers::Workers workers({}, log);
  {
    // Releases a blocked Take on every exit, a failed assertion included, before ~Workers joins.
    const auto release = wil::scope_exit([&list] { list->open.release(kEveryRun); });
    AmbientRefresh ambient(
        workers, log,
        std::make_unique<snapshot::ProcessSnapshotter>(
            std::make_unique<BlockingProcessList>(list),
            std::make_unique<snapshot::NtProcessorSource>(),
            std::make_unique<snapshot::NativeProcessOpener>(), snapshot::NativeAccountLookup(),
            std::make_unique<snapshot::UnavailableGuiResources>(),
            std::make_unique<snapshot::NativeServiceList>()),
        std::make_unique<snapshot::SystemSnapshotter>(
            std::make_unique<snapshot::NtProcessorSource>(),
            std::make_unique<snapshot::NtSystemIoSource>(),
            std::make_unique<snapshot::UnavailableDiskSource>(L"mock"),
            std::make_unique<snapshot::UnavailableAdapterSource>(L"mock")));
    ambient.Start(kFast);
    ASSERT_TRUE(WaitUntil([&list] { return list->calls.load() == 1; }));
    ambient.Start(kFast);
    EXPECT_FALSE(WaitUntil([&list] { return list->inside.load() > 1; }, kOverlapWindow));
    ambient.Stop();
  }
  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(list->most_inside.load(), 1);
}

[[nodiscard]] std::unique_ptr<snapshot::ProcessSnapshotter> BlockingSnapshotter(
    std::shared_ptr<BlockingList> list) {
  return std::make_unique<snapshot::ProcessSnapshotter>(
      std::make_unique<BlockingProcessList>(std::move(list)),
      std::make_unique<snapshot::NtProcessorSource>(),
      std::make_unique<snapshot::NativeProcessOpener>(), snapshot::NativeAccountLookup(),
      std::make_unique<snapshot::UnavailableGuiResources>(),
      std::make_unique<snapshot::NativeServiceList>());
}

// RunNow while a timer run is inside Take: a stop requested first ends it with ERROR_CANCELLED;
// otherwise it waits for that run, then runs, publishes and calls the listener with its pair.
TEST(AmbientRefreshTest, RunNowWaitsForTheRunInProgressAndCallsTheListener) {
  constexpr std::ptrdiff_t kEveryRun = 1000;
  auto list = std::make_shared<BlockingList>();
  RecordingLogSink log;
  workers::Workers workers({}, log);
  {
    // Releases a blocked Take on every exit, a failed assertion included.
    const auto release = wil::scope_exit([&list] { list->open.release(kEveryRun); });
    AmbientRefresh ambient(workers, log, BlockingSnapshotter(list),
                           std::make_unique<snapshot::SystemSnapshotter>(
                               std::make_unique<snapshot::NtProcessorSource>(),
                               std::make_unique<snapshot::NtSystemIoSource>(),
                               std::make_unique<snapshot::UnavailableDiskSource>(L"mock"),
                               std::make_unique<snapshot::UnavailableAdapterSource>(L"mock")));
    // Shared with the listener: a run that read it before its removal can still call it.
    struct Heard {
      std::mutex mutex;
      std::vector<std::uint64_t> ticks;
    };
    auto heard = std::make_shared<Heard>();
    ambient.SetPublished([heard](const Latest& latest) {
      const std::scoped_lock lock(heard->mutex);
      heard->ticks.push_back(latest.ticks);
    });
    ambient.Start(kInterval);
    ASSERT_TRUE(WaitUntil([&list] { return list->calls.load() == 1; }));
    ambient.Stop();

    std::stop_source stopped;
    stopped.request_stop();
    const Result<Latest> canceled = ambient.RunNow(stopped.get_token());
    ASSERT_FALSE(canceled);
    EXPECT_EQ(canceled.error().code(), snapshot::kErrorCancelled);

    // A timer entry already due at Stop can run once more, before or after RunNow.
    list->open.release(kEveryRun);
    const Result<Latest> ran = ambient.RunNow(std::stop_token());
    ASSERT_TRUE(ran) << ran.error().ToString();
    EXPECT_GE(ran->ticks, 2U);
    EXPECT_EQ(list->most_inside.load(), 1);
    ambient.SetPublished(Listener());
    const std::scoped_lock lock(heard->mutex);
    ASSERT_FALSE(heard->ticks.empty());
    EXPECT_EQ(heard->ticks.front(), 1U);
    EXPECT_NE(std::ranges::find(heard->ticks, ran->ticks), heard->ticks.end());
  }
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// A lookup blocked at shutdown (a domain controller that does not answer): the shutdown returns
// with an INFO line and no WARN, and qi-sid is the one qi- thread left until the lookup returns.
TEST(AmbientRefreshTest, ALookupBlockedAtShutdownLeavesOnlyQiSidRunning) {
  struct Gate {
    std::binary_semaphore open{0};
    std::atomic<bool> entered{false};
  };
  auto gate = std::make_shared<Gate>();
  RecordingLogSink log;
  {
    workers::Workers workers({}, log);
    Snapshotters sources =
        SystemSources([gate](std::span<const std::byte> /*sid*/) -> Result<std::wstring> {
          gate->entered.store(true);
          gate->open.acquire();
          return std::wstring(L"MOCK\\user");
        });
    AmbientRefresh ambient(workers, log, std::move(sources.processes), std::move(sources.system));
    ambient.Start(kInterval);
    ASSERT_TRUE(WaitUntil([&gate] { return gate->entered.load(); }));
    const auto start = std::chrono::steady_clock::now();
    workers.Shutdown(workers::Trigger::kRunEnd);
    EXPECT_LT(std::chrono::steady_clock::now() - start, kThreadsBound);
  }
  EXPECT_EQ(log.Count(L"INFO shutdown: qi-sid still running"), 1U);
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  EXPECT_EQ(test_support::QiThreadNames(), std::vector<std::wstring>{L"qi-sid"});
  gate->open.release();
  EXPECT_TRUE(test_support::QiThreadsAfter(kThreadsBound).empty());
}

}  // namespace
}  // namespace qi::history
