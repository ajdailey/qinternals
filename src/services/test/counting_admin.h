// The admin lane's counting tests, shared by the two kinds of counters session: sources that wrap
// the system's, and the fixture that counts, drains the updates and looks for the session.

#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "counter_source.h"
#include "counting.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/session.h"
#include "qi/etw/session_name.h"
#include "qi/native/etw_calls.h"
#include "qi/native/performance_clock.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {

inline constexpr std::chrono::milliseconds kAdminBound{30000};
inline constexpr std::chrono::milliseconds kAdminPoll{50};
inline constexpr std::chrono::milliseconds kAdminInterval{250};
inline constexpr std::uint64_t kAdminGeneration = 3;
inline constexpr std::uint32_t kErrorOperationAborted = 995;
// How long a holding CountingSource keeps a start.
inline constexpr std::chrono::milliseconds kStartHold{5000};

// The system source, counting its starts; with `hold`, a start keeps the attempt's lock for
// kStartHold after the session runs, as a slow StartTraceW does. Each stop by name writes "stop by
// name <n>" to stderr, for the parent of a child that the shutdown ends.
template <typename Event>
class CountingSource final : public CounterSource<Event> {
 public:
  CountingSource(std::unique_ptr<CounterSource<Event>> system, bool hold)
      : system_(std::move(system)), hold_(hold) {}

  bool Elevated() override { return system_->Elevated(); }
  native::PerformanceClock Clock() override { return system_->Clock(); }
  Result<void> StopByName() override {
    Result<void> stopped = system_->StopByName();
    std::fputws(std::format(L"stop by name {}\n", stops_by_name_.fetch_add(1) + 1).c_str(), stderr);
    std::fflush(stderr);
    return stopped;
  }
  Result<std::unique_ptr<CounterRun>> Start(CounterSink<Event> sink, CounterEnded ended) override {
    Result<std::unique_ptr<CounterRun>> run = system_->Start(std::move(sink), std::move(ended));
    starts_.fetch_add(1);
    if (hold_) {
      std::this_thread::sleep_for(kStartHold);
    }
    return run;
  }
  [[nodiscard]] int starts() const noexcept { return starts_.load(); }

 private:
  std::unique_ptr<CounterSource<Event>> system_;
  bool hold_;
  std::atomic<int> starts_{0};
  std::atomic<int> stops_by_name_{0};
};

// The system source, whose consumer is reported failed as soon as the session runs.
template <typename Event>
class FailingConsumerSource final : public CounterSource<Event> {
 public:
  explicit FailingConsumerSource(std::unique_ptr<CounterSource<Event>> system)
      : system_(std::move(system)) {}

  bool Elevated() override { return system_->Elevated(); }
  native::PerformanceClock Clock() override { return system_->Clock(); }
  Result<void> StopByName() override { return system_->StopByName(); }
  Result<std::unique_ptr<CounterRun>> Start(CounterSink<Event> sink, CounterEnded ended) override {
    Result<std::unique_ptr<CounterRun>> run = system_->Start(std::move(sink), ended);
    if (run) {
      ended(Error::Win32(kErrorOperationAborted, L"consumer failed in the test"));
    }
    return run;
  }

 private:
  std::unique_ptr<CounterSource<Event>> system_;
};

// Counting of one kind over this system's session. Every member is public: helpers of the tests
// reach them.
template <typename Kind>
class CountingAdminTest : public ::testing::Test {
 public:
  using Event = typename Kind::Event;
  using Update = CounterUpdateOf<typename Kind::Table>;

  // `kind`: the session's and its consumer thread's.
  explicit CountingAdminTest(std::wstring_view kind) : kind_(kind) {}
  void SetUp() override {
    const Result<ProcessKey> self = etw::ThisProcessKey();
    ASSERT_TRUE(self.has_value());
    session_name_ = etw::SessionName(kind_, *self);
  }
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  void Count(Counting<Kind>& counting, CounterSubscriber subscriber) {
    counting.Count(
        subscriber, kAdminInterval, kAdminGeneration,
        [this](std::uint64_t /*generation*/, const Update& update) { latest_ = update; });
  }
  bool DrainUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + kAdminBound;
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      if (dispatcher_.WaitForPost(kAdminPoll)) {
        static_cast<void>(dispatcher_.Drain());
      }
    }
    return done();
  }
  [[nodiscard]] bool Is(CounterStatus status) const {
    return latest_.has_value() && latest_->status == status;
  }
  [[nodiscard]] static std::size_t SessionsNamed(const std::wstring& name) {
    const Result<std::vector<std::wstring>> names = native::ListSessionNames();
    return names ? static_cast<std::size_t>(std::ranges::count(*names, name)) : 0;
  }
  // How many sessions carry this process's session name.
  [[nodiscard]] std::size_t SessionsListed() const { return SessionsNamed(session_name_); }
  [[nodiscard]] bool SessionListed() const { return SessionsListed() != 0; }
  // Polls until no session is named `name`, or the bound passes.
  [[nodiscard]] static bool SessionGone(const std::wstring& name) {
    const auto deadline = std::chrono::steady_clock::now() + kAdminBound;
    while (SessionsNamed(name) != 0 && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(kAdminPoll);
    }
    return SessionsNamed(name) == 0;
  }
  [[nodiscard]] bool SessionGone() const { return SessionGone(session_name_); }
  // Polls until no consumer thread of the session runs, or the bound passes. The pool and timer
  // threads run until Workers shuts down.
  [[nodiscard]] bool ConsumerThreadGone() const {
    const auto running = [this] {
      return std::ranges::contains(test_support::QiThreadNames(), L"qi-etw-" + kind_);
    };
    const auto deadline = std::chrono::steady_clock::now() + kAdminBound;
    while (running() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(kAdminPoll);
    }
    return !running();
  }
  // Counts with the system source until the session runs.
  void StartCounting(Counting<Kind>& counting, CounterSubscriber subscriber) {
    Count(counting, subscriber);
    ASSERT_TRUE(DrainUntil([this] { return latest_.has_value(); }));
    ASSERT_TRUE(Is(CounterStatus::kCounting))
        << (latest_ && latest_->error ? latest_->error->ToString() : std::wstring());
    EXPECT_TRUE(SessionListed());
  }
  // Echoes: a shutdown that ends the process tells why in a WARN only.
  test_support::RecordingLogSink log_{true};
  workers::Workers workers_{{}, log_};
  test_support::ManualDispatcher dispatcher_;
  std::optional<Update> latest_;
  std::wstring kind_;
  std::wstring session_name_;
};

}  // namespace qi::services::detail
