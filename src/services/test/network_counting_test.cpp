// NetworkCounting on Workers with a ManualDispatcher and a fake CounterSource: unelevated, no
// start is attempted; a failed start is unavailable with one WARN and tried again after a stop; a
// running session's events reach the table, and their rate once their interval ends; a consumer
// that ends stops the session at the next update; the last Stop and shutdown step 4 stop it; a
// second Count keeps it; a start of an earlier show delivers nothing to the next; a start that
// hangs leaves the stop to go by name. Two subscribers share one session: a hide of one keeps it, a
// hand-over before the posted stop runs keeps it, each receives each update with its own
// generation, and a Stop after shutdown step 1 leaves the stop to step 4. Each task names the
// network counters.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "counting.h"
#include "counting_fakes.h"
#include "qi/common/error.h"
#include "qi/etw/kernel_network.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

using std::chrono::milliseconds;

constexpr milliseconds kQuietWait{100};  // Five intervals with nothing delivered.
constexpr std::chrono::hours kHour{1};
constexpr std::uint64_t kOtherGeneration = 70;
constexpr CounterSubscriber kList = CounterSubscriber::kNetworkList;
constexpr CounterSubscriber kProcesses = CounterSubscriber::kProcessList;
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorOperationAborted = 995;
constexpr std::uint32_t kPid = 4100;
constexpr std::uint16_t kPort = 50001;
constexpr std::uint32_t kSize = 1000;

class NetworkCountingTest : public CountingFixture<NetworkSessionKind> {
 public:
  void Count(NetworkCounting& counting) { CountingFixture::Count(counting, kList); }
  // kProcesses counts, its updates in other_.
  void CountOther(NetworkCounting& counting) {
    counting.Count(kProcesses, kInterval, kOtherGeneration,
                   [this](std::uint64_t generation, const CounterUpdate& update) {
                     EXPECT_EQ(generation, kOtherGeneration);
                     other_.push_back(update);
                   });
  }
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
  constexpr std::uint64_t kBoth = 2 * std::uint64_t{kSize};
  // An update between the two events has the first alone.
  const auto received = [this] {
    const auto& table = updates_.back().table;
    return table ? table->Find(UdpRow()).value_or(EndpointCounts{}).bytes_received : 0;
  };
  ASSERT_TRUE(DrainUntil(
      [this, received] { return LastIs(CounterStatus::kCounting) && received() >= kBoth; }));
  EXPECT_EQ(received(), kBoth);
  EXPECT_EQ(updates_.back().events_lost, kLost);
}

TEST_F(NetworkCountingTest, ItsTasksNameTheNetworkCounters) {
  EXPECT_EQ(NamesOfItsTasks(),
            (std::vector<std::wstring>{L"network counters start", L"network counters network list",
                                       L"network counters join", L"network counters process list",
                                       L"network counters update", L"network counters last stop",
                                       L"network counters stop"}));
}

// The event's time stamp and the source's clock give the rate: once the clock is past the wait for
// late events, the interval the event is in shows.
TEST_F(NetworkCountingTest, AnEventsRateShowsOnceItsIntervalEnds) {
  const auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  EXPECT_FALSE(updates_.back().table->rates_known);
  record_->sink(UdpReceive(), kClockStart + kFrequency);
  record_->Advance(4);
  ASSERT_TRUE(
      DrainUntil([this] { return updates_.back().table && updates_.back().table->rates_known; }));
  EXPECT_EQ(updates_.back().table->traffic->RateOf({.pid = kPid, .create_time = 0}), 667U)
      << "1,000 bytes in 1.5 s";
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
  EXPECT_LT(std::chrono::steady_clock::now() - before, kCountingBound / 2);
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
