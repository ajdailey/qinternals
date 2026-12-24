// NetworkCounting on Workers with a ManualDispatcher and a fake CounterSource: unelevated, no
// start is attempted; a failed start is unavailable with one WARN and tried again after a stop; a
// running session's events reach the table, and their rate once their interval ends; a consumer
// that ends stops the session at the next update; the last Stop and shutdown step 4 stop it; a
// second Count keeps it; a start of an earlier show delivers nothing to the next; a start that
// hangs leaves the stop to go by name. Two subscribers share one session: a hide of one keeps it, a
// hand-over before the posted stop runs keeps it, each receives each update with its own
// generation, and a Stop after shutdown step 1 leaves the stop to step 4.

#include "network_counting.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/kernel_network.h"
#include "qi/native/performance_clock.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

using std::chrono::milliseconds;

constexpr milliseconds kBound{10000};
constexpr milliseconds kPoll{20};
constexpr milliseconds kInterval{20};
constexpr milliseconds kQuietWait{100};  // Five intervals with nothing delivered.
constexpr std::chrono::hours kHour{1};
constexpr std::uint64_t kGeneration = 7;
constexpr std::uint64_t kOtherGeneration = 70;
constexpr CounterSubscriber kList = CounterSubscriber::kNetworkList;
constexpr CounterSubscriber kProcesses = CounterSubscriber::kProcessList;
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorOperationAborted = 995;
constexpr std::uint32_t kPid = 4100;
constexpr std::uint16_t kPort = 50001;
constexpr std::uint32_t kSize = 1000;
constexpr std::uint64_t kLost = 3;
constexpr std::int64_t kFrequency = 10'000'000;
constexpr std::int64_t kClockStart = 500 * kFrequency;

// What the fake source and its runs record; shared with the test.
struct Record {
  std::mutex mutex;
  std::condition_variable changed;
  bool elevated = true;
  std::optional<Error> start_error;  // For every start.
  std::optional<Error> first_error;  // For the first start only.
  bool hold_starts = false;          // Each start waits, at most kBound, for `released` to pass it.
  int released = 0;                  // Starts let through while held.
  int starts = 0;
  int runs_alive = 0;
  int stops_by_name = 0;
  CounterSink sink;
  CounterEnded ended;
  std::atomic<std::int64_t> clock{kClockStart};  // The source's: it stands still unless set.
  std::int64_t start_ticks = 0;                  // How far a start moves it.
};

class FakeRun final : public CounterRun {
 public:
  explicit FakeRun(std::shared_ptr<Record> record) : record_(std::move(record)) {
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

 private:
  std::shared_ptr<Record> record_;
};

class FakeSource final : public CounterSource {
 public:
  explicit FakeSource(std::shared_ptr<Record> record) : record_(std::move(record)) {}

  bool Elevated() override {
    const std::scoped_lock lock(record_->mutex);
    return record_->elevated;
  }
  native::PerformanceClock Clock() override {
    return {.frequency = kFrequency, .counter = record_->clock.load(), .system_time = 0};
  }
  Result<std::unique_ptr<CounterRun>> Start(CounterSink sink, CounterEnded ended) override {
    {
      std::unique_lock lock(record_->mutex);
      const int start = ++record_->starts;
      record_->clock.fetch_add(record_->start_ticks);
      record_->changed.notify_all();
      if (record_->hold_starts) {
        static_cast<void>(record_->changed.wait_for(
            lock, kBound, [this, start] { return record_->released >= start; }));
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
    return std::make_unique<FakeRun>(record_);
  }
  Result<void> StopByName() override {
    const std::scoped_lock lock(record_->mutex);
    ++record_->stops_by_name;
    return {};
  }

 private:
  std::shared_ptr<Record> record_;
};

// Every member is public, as the fakes' are.
class NetworkCountingTest : public ::testing::Test {
 public:
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  [[nodiscard]] std::unique_ptr<NetworkCounting> Make() {
    return std::make_unique<NetworkCounting>(workers_, dispatcher_, log_,
                                             std::make_unique<FakeSource>(record_));
  }
  void Count(NetworkCounting& counting) {
    counting.Count(kList, kInterval, kGeneration,
                   [this](std::uint64_t generation, const CounterUpdate& update) {
                     EXPECT_EQ(generation, kGeneration);
                     updates_.push_back(update);
                   });
  }
  // kProcesses counts, its updates in other_.
  void CountOther(NetworkCounting& counting) {
    counting.Count(kProcesses, kInterval, kOtherGeneration,
                   [this](std::uint64_t generation, const CounterUpdate& update) {
                     EXPECT_EQ(generation, kOtherGeneration);
                     other_.push_back(update);
                   });
  }
  // Drains until `done` holds or the bound passes; whether it holds.
  bool DrainUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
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
  // Waits, at most kBound, until no run is left; whether none is.
  [[nodiscard]] bool RunsEnd() {
    return DrainUntil([this] { return RunsAlive() == 0; });
  }
  // Waits, at most kBound, for the fake's `count`th start to begin.
  [[nodiscard]] bool StartBegun(int count) {
    std::unique_lock lock(record_->mutex);
    return record_->changed.wait_for(lock, kBound,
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
  std::shared_ptr<Record> record_ = std::make_shared<Record>();
  std::vector<CounterUpdate> updates_;
  std::vector<CounterUpdate> other_;
};

// The error code of `update`; 0 without an error.
[[nodiscard]] std::uint32_t ErrorCode(const CounterUpdate& update) {
  return update.error ? update.error.value_or(Error::Win32(0, L"")).code() : 0;
}

[[nodiscard]] etw::NetworkEvent UdpReceive() {
  etw::NetworkEvent event;
  event.protocol = etw::NetworkProtocol::kUdp;
  event.direction = etw::NetworkDirection::kReceive;
  event.pid = kPid;
  event.local_port = kPort;
  event.size = kSize;
  return event;
}

[[nodiscard]] snapshot::EndpointRow UdpRow() {
  snapshot::EndpointRow row;
  row.protocol = snapshot::Protocol::kUdp;
  row.local_port = kPort;
  row.pid = kPid;
  return row;
}

TEST_F(NetworkCountingTest, UnelevatedNoStartIsAttempted) {
  record_->elevated = false;
  const auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kAdministrator); }));
  EXPECT_EQ(Starts(), 0);
  EXPECT_EQ(updates_.back().table, nullptr);
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
}

TEST_F(NetworkCountingTest, AFailedStartIsUnavailableWithOneWarnAndIsTriedAgain) {
  record_->start_error = Error::Win32(kErrorAccessDenied, L"StartTraceW");
  const auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kUnavailable); }));
  EXPECT_EQ(ErrorCode(updates_.back()), kErrorAccessDenied);
  // Several updates later, still one WARN.
  const std::size_t seen = updates_.size();
  ASSERT_TRUE(DrainUntil([this, seen] { return updates_.size() >= seen + 3; }));
  EXPECT_EQ(log_.Count(L"WARN"), 1U);
  EXPECT_EQ(Starts(), 1);

  counting->Stop(kList);
  ASSERT_TRUE(DrainUntil([this] { return dispatcher_.queued() == 0; }));
  record_->start_error.reset();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  EXPECT_EQ(Starts(), 2);
}

TEST_F(NetworkCountingTest, EventsReachTheTable) {
  const auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  EXPECT_NE(updates_.back().since, std::chrono::system_clock::time_point{});
  record_->sink(UdpReceive(), kClockStart);
  record_->sink(UdpReceive(), kClockStart);
  ASSERT_TRUE(DrainUntil([this] {
    return LastIs(CounterStatus::kCounting) && updates_.back().table &&
           updates_.back().table->Find(UdpRow()).has_value();
  }));
  EXPECT_EQ(updates_.back().table->Find(UdpRow()).value_or(EndpointCounts{}).bytes_received,
            2 * kSize);
  EXPECT_EQ(updates_.back().events_lost, kLost);
}

// The event's time stamp and the source's clock give the rate: once the clock is past the wait for
// late events, the interval the event is in shows. The first begins once the session has started.
TEST_F(NetworkCountingTest, AnEventsRateShowsOnceItsIntervalEnds) {
  record_->start_ticks = kFrequency / 2;
  const auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  EXPECT_FALSE(updates_.back().table->rates_known);
  record_->sink(UdpReceive(), kClockStart + kFrequency);
  record_->clock.store(kClockStart + (4 * kFrequency));
  ASSERT_TRUE(
      DrainUntil([this] { return updates_.back().table && updates_.back().table->rates_known; }));
  EXPECT_EQ(updates_.back().table->traffic->RateOf(kPid), kSize) << "in 1 s: from 0.5 s to 1.5 s";
}

TEST_F(NetworkCountingTest, AConsumerThatEndsStopsTheSession) {
  const auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  record_->ended(Error::Win32(kErrorOperationAborted, L"ProcessTrace returned"));
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kUnavailable); }));
  EXPECT_EQ(ErrorCode(updates_.back()), kErrorOperationAborted);
  EXPECT_EQ(RunsAlive(), 0);
  EXPECT_EQ(log_.Count(L"WARN"), 1U);
}

TEST_F(NetworkCountingTest, TheLastStopStopsTheSessionAfterTheDrainAndDeliversNothingMore) {
  const auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  counting->Stop(kList);
  const std::size_t seen = updates_.size();
  std::this_thread::sleep_for(kQuietWait);
  EXPECT_EQ(RunsAlive(), 1) << "the stop waits for its posted task";
  ASSERT_TRUE(RunsEnd());
  std::this_thread::sleep_for(kQuietWait);
  static_cast<void>(dispatcher_.Drain());
  EXPECT_EQ(updates_.size(), seen);
}

TEST_F(NetworkCountingTest, ShutdownStepFourStopsARunningSession) {
  const auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_EQ(RunsAlive(), 0);
}

TEST_F(NetworkCountingTest, ASecondCountKeepsTheSession) {
  const auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  record_->sink(UdpReceive(), kClockStart);
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] {
    return updates_.back().table && updates_.back().table->Find(UdpRow()).has_value();
  }));
  EXPECT_EQ(Starts(), 1);
  EXPECT_EQ(RunsAlive(), 1);
}

// A start that returns after a hide and the next show delivers nothing to that show.
TEST_F(NetworkCountingTest, AStartOfAnEarlierShowDeliversNothingToTheNext) {
  record_->hold_starts = true;
  record_->first_error = Error::Win32(kErrorAccessDenied, L"StartTraceW");
  const auto counting = Make();
  std::vector<std::pair<std::uint64_t, CounterStatus>> seen;
  const auto record = [&seen](std::uint64_t generation, const CounterUpdate& update) {
    seen.emplace_back(generation, update.status);
  };
  counting->Count(kList, kInterval, kGeneration, record);
  ASSERT_TRUE(StartBegun(1));
  counting->Stop(kList);
  static_cast<void>(dispatcher_.Drain());  // The posted stop runs: the next Count starts again.
  counting->Count(kList, kInterval, kGeneration + 1, record);
  Release(1);
  // The first start returns and offers while the second waits inside the fake.
  ASSERT_TRUE(StartBegun(2));
  std::this_thread::sleep_for(kQuietWait);
  static_cast<void>(dispatcher_.Drain());
  EXPECT_TRUE(seen.empty());
  Release(2);
  ASSERT_TRUE(DrainUntil([&seen] { return !seen.empty(); }));
  EXPECT_EQ(seen.front(), std::pair(kGeneration + 1, CounterStatus::kCounting));
}

// A worker that does not return from a session call leaves the lock held: the stop goes by name
// within the bound instead of waiting for it.
TEST_F(NetworkCountingTest, AStopWhileAStartHangsStopsTheSessionByName) {
  record_->hold_starts = true;
  auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(StartBegun(1));
  const auto before = std::chrono::steady_clock::now();
  counting.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - before, kBound / 2);
  {
    const std::scoped_lock lock(record_->mutex);
    EXPECT_EQ(record_->stops_by_name, 1);
  }
  EXPECT_EQ(log_.Count(L"WARN"), 1U);
  Release(1);
}

// A hide of one subscriber keeps the session for the other; each receives every update with its
// own generation (the helpers check it).
TEST_F(NetworkCountingTest, TwoSubscribersShareOneSessionAndAHideOfOneKeepsIt) {
  const auto counting = Make();
  Count(*counting);
  CountOther(*counting);
  ASSERT_TRUE(DrainUntil([this] {
    return LastIs(CounterStatus::kCounting) && !other_.empty() &&
           other_.back().status == CounterStatus::kCounting;
  }));
  EXPECT_EQ(Starts(), 1);
  record_->sink(UdpReceive(), kClockStart);
  ASSERT_TRUE(DrainUntil([this] {
    return !other_.empty() && other_.back().table && other_.back().table->Find(UdpRow()) &&
           updates_.back().table && updates_.back().table->Find(UdpRow());
  }));
  EXPECT_EQ(updates_.back().table->traffic->by_pid.at(kPid).bytes_received, kSize) << "per PID";
  counting->Stop(kList);
  const std::size_t seen = updates_.size();
  const std::size_t other_seen = other_.size();
  ASSERT_TRUE(DrainUntil([this, other_seen] { return other_.size() >= other_seen + 3; }));
  EXPECT_EQ(updates_.size(), seen) << "nothing reaches a stopped subscriber";
  EXPECT_EQ(RunsAlive(), 1);
  EXPECT_EQ(Starts(), 1);
}

// The tab switch: one list stops and the other counts before the posted stop runs. The session
// keeps running and its counts, and the joining list receives them at once.
TEST_F(NetworkCountingTest, AHandOverBeforeTheDrainKeepsTheSession) {
  const auto counting = Make();
  CountOther(*counting);
  ASSERT_TRUE(DrainUntil([this] { return !other_.empty(); }));
  record_->sink(UdpReceive(), kClockStart);
  ASSERT_TRUE(DrainUntil(
      [this] { return other_.back().table && other_.back().table->Find(UdpRow()).has_value(); }));
  counting->Stop(kProcesses);
  // An interval past the bound: only the join can deliver.
  counting->Count(kList, kHour, kGeneration,
                  [this](std::uint64_t /*generation*/, const CounterUpdate& update) {
                    updates_.push_back(update);
                  });
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  ASSERT_NE(updates_.front().table, nullptr);
  EXPECT_EQ(updates_.front().table->Find(UdpRow()).value_or(EndpointCounts{}).bytes_received, kSize)
      << "the counts carry over";
  // The posted stop has run. Had it ended the session, this Count starts a new one, whose start
  // the fake records before the update reaches other_; kept, it joins.
  const std::size_t other_seen = other_.size();
  CountOther(*counting);
  ASSERT_TRUE(DrainUntil([this, other_seen] { return other_.size() > other_seen; }));
  EXPECT_EQ(Starts(), 1);
  EXPECT_EQ(RunsAlive(), 1);
}

// After shutdown step 1 the Dispatcher drops the posted stop: step 4 stops the session.
TEST_F(NetworkCountingTest, AStopAfterTheDispatcherClosedLeavesTheStopToStepFour) {
  const auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  dispatcher_.Close();
  counting->Stop(kList);
  std::this_thread::sleep_for(kQuietWait);
  static_cast<void>(dispatcher_.Drain());
  EXPECT_EQ(RunsAlive(), 1);
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_EQ(RunsAlive(), 0);
  const std::scoped_lock lock(record_->mutex);
  EXPECT_EQ(record_->stops_by_name, 0);
}

}  // namespace
}  // namespace qi::services::detail
