// The rundown's counts and its sharing: what makes a rundown incomplete; MapFileRundown runs one
// rundown at a time, a caller arriving during a run shares its result, a later caller starts a new
// one unless the last complete result is within its reuse period and the cap, and a waiting
// caller's stop ends its wait. rundown_collector_test.cpp covers the naming of the views,
// map_file_rundown_run_test.cpp the run itself.

#include "qi/etw/map_file_rundown.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <new>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/native/etw_calls.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::etw {
namespace {

constexpr std::chrono::seconds kBound{5};
constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::size_t kFailed = 99;  // A result size no run gives.

// `count` views of a run that lost nothing.
[[nodiscard]] RundownViews CompleteViews(std::size_t count) {
  RundownViews views;
  views.views.resize(count);
  views.counts.file_io.at(file_io::kMapFileRundownStart) = 1;
  views.counts.image_starts = 1;
  views.counts.losses = native::EtwLosses{};
  return views;
}

// Each loss alone makes a rundown incomplete, as no map event or no image start event does; views
// without a name and a run without FileRundown events do not.
TEST(RundownCountsTest, AnyLossOrDecodeFailureIsIncomplete) {
  RundownCounts complete = CompleteViews(0).counts;
  complete.view_keys = 2;
  complete.keys_without_name = 1;
  EXPECT_TRUE(complete.Complete());
  RundownCounts counts = complete;
  counts.losses = native::EtwLosses{.events_lost = 1, .real_time_buffers_lost = 0};
  EXPECT_FALSE(counts.Complete());
  counts = complete;
  counts.losses = native::EtwLosses{.events_lost = 0, .real_time_buffers_lost = 1};
  EXPECT_FALSE(counts.Complete());
  counts = complete;
  counts.losses.reset();
  EXPECT_FALSE(counts.Complete()) << "losses unknown";
  counts = complete;
  counts.lost_notices = 1;
  EXPECT_FALSE(counts.Complete());
  counts = complete;
  counts.decode_failures = 1;
  EXPECT_FALSE(counts.Complete());
  counts = complete;
  counts.file_io.at(file_io::kMapFileRundownStart) = 0;
  EXPECT_FALSE(counts.Complete()) << "no map event";
  counts = complete;
  counts.image_starts = 0;
  EXPECT_FALSE(counts.Complete()) << "no image start event";
}

// A run that blocks until released and returns one view per run so far.
struct HeldRun {
  std::mutex mutex;
  std::condition_variable changed;
  bool released = false;
  int runs = 0;

  [[nodiscard]] MapFileRundown::Run Function() {
    return [this](const std::stop_token& /*stop*/) -> Result<RundownViews> {
      std::unique_lock lock(mutex);
      const int run = ++runs;
      changed.notify_all();
      changed.wait(lock, [this] { return released; });
      return CompleteViews(static_cast<std::size_t>(run));
    };
  }
  void WaitRunning(int count) {
    std::unique_lock lock(mutex);
    changed.wait_for(lock, kBound, [this, count] { return runs >= count; });
  }
  void Release() {
    const std::scoped_lock lock(mutex);
    released = true;
    changed.notify_all();
  }
};

void WaitForWaiter(MapFileRundown& rundown) {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (rundown.waiting() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(rundown.waiting(), 1U);
}

TEST(MapFileRundownTest, ACallerDuringARunSharesItAndALaterOneStartsAnother) {
  test_support::RecordingLogSink log;
  HeldRun held;
  MapFileRundown rundown(held.Function());
  std::atomic<std::size_t> first{0};
  std::atomic<std::size_t> second{0};
  {
    workers::Workers workers({}, log);
    static_cast<void>(workers.Submit(workers::Pool::kIo, L"first", [&](const std::stop_token& s) {
      const Result<RundownViews> views = rundown.Views(s);
      first.store(views ? views->views.size() : kFailed);
    }));
    held.WaitRunning(1);
    static_cast<void>(workers.Submit(workers::Pool::kIo, L"second", [&](const std::stop_token& s) {
      const Result<RundownViews> views = rundown.Views(s);
      second.store(views ? views->views.size() : kFailed);
    }));
    WaitForWaiter(rundown);
    held.Release();
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while ((first.load() == 0 || second.load() == 0) &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    workers.Shutdown(workers::Trigger::kRunEnd);
  }
  EXPECT_EQ(first.load(), 1U);
  EXPECT_EQ(second.load(), 1U);
  EXPECT_EQ(held.runs, 1);
  const Result<RundownViews> later = rundown.Views(std::stop_token());
  ASSERT_TRUE(later.has_value());
  EXPECT_EQ(later->views.size(), 2U);
  EXPECT_EQ(held.runs, 2);
}

TEST(MapFileRundownTest, AWaitingCallersStopEndsItsWait) {
  test_support::RecordingLogSink log;
  HeldRun held;
  MapFileRundown rundown(held.Function());
  workers::Workers workers({}, log);
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"runner", [&](const std::stop_token& s) {
    const Result<RundownViews> views = rundown.Views(s);
    EXPECT_TRUE(views.has_value());
  }));
  held.WaitRunning(1);
  std::stop_source stop;
  std::atomic<std::uint32_t> code{0};
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"waiter", [&](const std::stop_token&) {
    const Result<RundownViews> views = rundown.Views(stop.get_token());
    code.store(views ? 0U : views.error().code());
  }));
  WaitForWaiter(rundown);
  stop.request_stop();
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (code.load() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(code.load(), kErrorCancelled);
  held.Release();
  workers.Shutdown(workers::Trigger::kRunEnd);
}

[[nodiscard]] std::size_t SizeOf(const Result<RundownViews>& views) {
  return views ? views->views.size() : kFailed;
}

// A clock the test moves.
struct TestClock {
  std::chrono::steady_clock::time_point now{};

  [[nodiscard]] MapFileRundown::Clock Function() {
    return [this] { return now; };
  }
};

// A result is reused within the caller's period and the cap, and discarded after.
TEST(MapFileRundownTest, TwoCallsWithinThePeriodStartOneRundown) {
  int runs = 0;
  TestClock clock;
  MapFileRundown rundown(
      [&runs](const std::stop_token& /*stop*/) -> Result<RundownViews> {
        ++runs;
        return CompleteViews(static_cast<std::size_t>(runs));
      },
      clock.Function());
  constexpr std::chrono::seconds kPeriod{5};
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kPeriod)), 1U);
  clock.now += kPeriod - std::chrono::seconds{1};
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kPeriod)), 1U);
  EXPECT_EQ(runs, 1);
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token())), 2U) << "no reuse asked";
  clock.now += kPeriod;
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kPeriod)), 3U) << "too old";
  clock.now += std::chrono::seconds{1};
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), std::chrono::hours{1})), 3U);
  clock.now += kMaxRundownReuse;
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), std::chrono::hours{1})), 4U) << "past the cap";
  EXPECT_EQ(runs, 4);
}

// A run whose result cannot be kept ends for its waiting callers too, and a later call runs again.
TEST(MapFileRundownTest, AFailureAfterTheRunEndsItForEveryCaller) {
  test_support::RecordingLogSink log;
  HeldRun held;
  std::atomic<bool> fails{true};
  MapFileRundown rundown(held.Function(), [&fails] {
    if (fails.load()) {
      throw std::bad_alloc();
    }
    return std::chrono::steady_clock::time_point{};
  });
  std::atomic<std::size_t> first{0};
  std::atomic<std::size_t> second{0};
  workers::Workers workers({}, log);
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"first", [&](const std::stop_token& s) {
    first.store(SizeOf(rundown.Views(s)));
  }));
  held.WaitRunning(1);
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"second", [&](const std::stop_token& s) {
    second.store(SizeOf(rundown.Views(s)));
  }));
  WaitForWaiter(rundown);
  held.Release();
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while ((first.load() == 0 || second.load() == 0) && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  EXPECT_EQ(first.load(), kFailed);
  EXPECT_EQ(second.load(), kFailed);
  fails.store(false);
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token())), 2U);
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// An incomplete result goes to its callers and is not kept: the next caller starts another run.
TEST(MapFileRundownTest, AnIncompleteResultIsNotReused) {
  int runs = 0;
  MapFileRundown rundown([&runs](const std::stop_token& /*stop*/) -> Result<RundownViews> {
    ++runs;
    RundownViews views = CompleteViews(2);
    views.counts.losses = native::EtwLosses{.events_lost = 1, .real_time_buffers_lost = 0};
    return views;
  });
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kMaxRundownReuse)), 2U);
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kMaxRundownReuse)), 2U);
  EXPECT_EQ(runs, 2);
}

}  // namespace
}  // namespace qi::etw
