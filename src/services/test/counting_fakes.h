// Counting's fakes, shared by the tests of its two kinds: a CounterSource that records its starts
// and hands the test its sink, and the fixture that drains the updates.

#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "counter_source.h"
#include "counting.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/performance_clock.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {

inline constexpr std::chrono::milliseconds kCountingBound{30000};
inline constexpr std::chrono::milliseconds kPoll{20};
inline constexpr std::chrono::milliseconds kInterval{20};
inline constexpr std::int64_t kFrequency = 10'000'000;
inline constexpr std::int64_t kClockStart = 500 * kFrequency;
inline constexpr std::uint64_t kSystemStart = 134'000'000'000'000'000;  // FILETIME, in 2025.
inline constexpr std::uint64_t kLost = 3;

// What the fake source and its runs record; shared with the test.
template <typename Event>
struct Record {
  std::mutex mutex;
  std::condition_variable changed;
  bool elevated = true;
  std::optional<Error> start_error;  // For every start.
  std::optional<Error> first_error;  // For the first start only.
  std::optional<Error> undecoded;    // CounterRun::Undecoded.
  bool hold_starts = false;  // Each start waits, at most kCountingBound, for `released` to pass it.
  int released = 0;          // Starts let through while held.
  int starts = 0;
  int runs_alive = 0;
  int stops_by_name = 0;
  CounterSink<Event> sink;
  CounterEnded ended;
  std::atomic<std::int64_t> clock{kClockStart};  // The source's: it stands still but for Advance.

  void Advance(std::int64_t seconds) { clock.fetch_add(seconds * kFrequency); }
};

template <typename Event>
class FakeRun final : public CounterRun {
 public:
  explicit FakeRun(std::shared_ptr<Record<Event>> record) : record_(std::move(record)) {
    const std::scoped_lock lock(record_->mutex);
    ++record_->runs_alive;
  }
  FakeRun(const FakeRun&) = delete;
  FakeRun& operator=(const FakeRun&) = delete;
  FakeRun(FakeRun&&) = delete;
  FakeRun& operator=(FakeRun&&) = delete;
  ~FakeRun() override {
    const std::scoped_lock lock(record_->mutex);
    --record_->runs_alive;
  }
  Result<std::uint64_t> Lost() override { return kLost; }
  std::optional<Error> Undecoded() override {
    const std::scoped_lock lock(record_->mutex);
    return record_->undecoded;
  }

 private:
  std::shared_ptr<Record<Event>> record_;
};

template <typename Event>
class FakeSource final : public CounterSource<Event> {
 public:
  explicit FakeSource(std::shared_ptr<Record<Event>> record) : record_(std::move(record)) {}

  bool Elevated() override {
    const std::scoped_lock lock(record_->mutex);
    return record_->elevated;
  }
  native::PerformanceClock Clock() override {
    const std::int64_t counter = record_->clock.load();
    return {.frequency = kFrequency,  // FILETIME's.
            .counter = counter,
            .system_time = kSystemStart + static_cast<std::uint64_t>(counter - kClockStart)};
  }
  Result<std::unique_ptr<CounterRun>> Start(CounterSink<Event> sink, CounterEnded ended) override {
    {
      std::unique_lock lock(record_->mutex);
      const int start = ++record_->starts;
      record_->changed.notify_all();
      if (record_->hold_starts) {
        static_cast<void>(record_->changed.wait_for(
            lock, kCountingBound, [this, start] { return record_->released >= start; }));
      }
      if (record_->start_error) {
        return std::unexpected(*record_->start_error);
      }
      if (start == 1 && record_->first_error) {
        return std::unexpected(*record_->first_error);
      }
      record_->sink = std::move(sink);
      record_->ended = std::move(ended);
    }
    return std::make_unique<FakeRun<Event>>(record_);
  }
  Result<void> StopByName() override {
    const std::scoped_lock lock(record_->mutex);
    ++record_->stops_by_name;
    return {};
  }

 private:
  std::shared_ptr<Record<Event>> record_;
};

// The task names in the order they first came. Any thread.
class TaskNames {
 public:
  void Add(std::wstring_view name) {
    const std::scoped_lock lock(mutex_);
    if (!std::ranges::contains(names_, name)) {
      names_.emplace_back(name);
    }
  }
  [[nodiscard]] std::vector<std::wstring> Taken() {
    const std::scoped_lock lock(mutex_);
    return names_;
  }

 private:
  std::mutex mutex_;
  std::vector<std::wstring> names_;
};

// Posts to `target` and records each task's name.
class NamingDispatcher final : public workers::Dispatcher {
 public:
  NamingDispatcher(workers::Dispatcher& target, TaskNames& names)
      : target_(&target), names_(&names) {}

  void Post(workers::TaskName name, workers::DispatchTask task) override {
    names_->Add(name.view());
    target_->Post(name, std::move(task));
  }
  void Close() override { target_->Close(); }

 private:
  workers::Dispatcher* target_;
  TaskNames* names_;
};

// Counting of one kind over a FakeSource. Every member is public, as the fakes' are.
template <typename Kind>
class CountingFixture : public ::testing::Test {
 public:
  using Event = typename Kind::Event;
  using Update = CounterUpdateOf<typename Kind::Table>;
  static constexpr std::uint64_t kGeneration = 7;

  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  [[nodiscard]] std::unique_ptr<Counting<Kind>> Make() {
    return std::make_unique<Counting<Kind>>(workers_, dispatcher_, log_,
                                            std::make_unique<FakeSource<Event>>(record_));
  }
  // `subscriber` counts, its updates in updates_.
  void Count(Counting<Kind>& counting, CounterSubscriber subscriber) {
    counting.Count(subscriber, kInterval, kGeneration,
                   [this](std::uint64_t generation, const Update& update) {
                     EXPECT_EQ(generation, kGeneration);
                     updates_.push_back(update);
                   });
  }
  // Drains until `done` holds or the bound passes; whether it holds.
  bool DrainUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + kCountingBound;
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      if (dispatcher_.WaitForPost(kPoll)) {
        static_cast<void>(dispatcher_.Drain());
      }
    }
    return done();
  }
  [[nodiscard]] bool LastIs(CounterStatus status) const {
    return !updates_.empty() && updates_.back().status == status;
  }
  [[nodiscard]] int RunsAlive() {
    const std::scoped_lock lock(record_->mutex);
    return record_->runs_alive;
  }
  [[nodiscard]] int Starts() {
    const std::scoped_lock lock(record_->mutex);
    return record_->starts;
  }
  // The names of every task of a session, in the order they first came: the network list counts,
  // the process list joins, the interval passes, both stop. An hour's interval keeps the updates
  // out until the join's delivery.
  [[nodiscard]] std::vector<std::wstring> NamesOfItsTasks() {
    constexpr std::chrono::hours kNoUpdate{1};
    constexpr std::size_t kBeforeTheStops = 5;
    TaskNames names;
    workers::Workers workers(
        {.before_submit = [&names](std::wstring_view name) { names.Add(name); }}, log_);
    NamingDispatcher dispatcher(dispatcher_, names);
    Counting<Kind> counting(workers, dispatcher, log_,
                            std::make_unique<FakeSource<Event>>(record_));
    int delivered = 0;
    const auto count = [&counting, &delivered](CounterSubscriber subscriber,
                                               std::chrono::milliseconds interval) {
      counting.Count(
          subscriber, interval, kGeneration,
          [&delivered](std::uint64_t /*generation*/, const Update& /*update*/) { ++delivered; });
    };
    count(CounterSubscriber::kNetworkList, kNoUpdate);
    EXPECT_TRUE(DrainUntil([&delivered] { return delivered == 1; }));
    count(CounterSubscriber::kProcessList, kNoUpdate);
    EXPECT_TRUE(DrainUntil([&delivered] { return delivered == 2; }));
    count(CounterSubscriber::kProcessList, kInterval);
    EXPECT_TRUE(DrainUntil([&names] { return names.Taken().size() >= kBeforeTheStops; }));
    counting.Stop(CounterSubscriber::kNetworkList);
    counting.Stop(CounterSubscriber::kProcessList);
    static_cast<void>(dispatcher_.Drain());  // The last stop's task submits the stop.
    workers.Shutdown(workers::Trigger::kRunEnd);
    return names.Taken();
  }
  // Waits, at most kCountingBound, until no run is left; whether none is.
  [[nodiscard]] bool RunsEnd() {
    return DrainUntil([this] { return RunsAlive() == 0; });
  }
  // Waits, at most kCountingBound, for the fake's `count`th start to begin.
  [[nodiscard]] bool StartBegun(int count) {
    std::unique_lock lock(record_->mutex);
    return record_->changed.wait_for(lock, kCountingBound,
                                     [this, count] { return record_->starts >= count; });
  }
  void Release(int count) {
    const std::scoped_lock lock(record_->mutex);
    record_->released = count;
    record_->changed.notify_all();
  }

  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  test_support::ManualDispatcher dispatcher_;
  std::shared_ptr<Record<Event>> record_ = std::make_shared<Record<Event>>();
  std::vector<Update> updates_;
};

}  // namespace qi::services::detail
