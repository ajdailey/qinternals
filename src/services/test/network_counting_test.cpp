// NetworkCounting on Workers with a ManualDispatcher and a fake CounterSource: unelevated, no
// start is attempted; a failed start is unavailable with one WARN and tried again after a stop; a
// running session's events reach the table; a consumer that ends stops the session at the next
// update; StopCounting and shutdown step 4 stop it; a second Count keeps it.

#include "network_counting.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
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
constexpr std::uint64_t kGeneration = 7;
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorOperationAborted = 995;
constexpr std::uint32_t kPid = 4100;
constexpr std::uint16_t kPort = 50001;
constexpr std::uint32_t kSize = 1000;
constexpr std::uint64_t kLost = 3;

// What the fake source and its runs record; shared with the test.
struct Record {
  std::mutex mutex;
  bool elevated = true;
  std::optional<Error> start_error;
  int starts = 0;
  int runs_alive = 0;
  CounterSink sink;
  CounterEnded ended;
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
  Result<std::unique_ptr<CounterRun>> Start(CounterSink sink, CounterEnded ended) override {
    {
      const std::scoped_lock lock(record_->mutex);
      ++record_->starts;
      if (record_->start_error) {
        return std::unexpected(*record_->start_error);
      }
      record_->sink = std::move(sink);
      record_->ended = std::move(ended);
    }
    return std::make_unique<FakeRun>(record_);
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
    counting.Count(kInterval, kGeneration,
                   [this](std::uint64_t generation, const CounterUpdate& update) {
                     EXPECT_EQ(generation, kGeneration);
                     updates_.push_back(update);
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

  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  test_support::ManualDispatcher dispatcher_;
  std::shared_ptr<Record> record_ = std::make_shared<Record>();
  std::vector<CounterUpdate> updates_;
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

  counting->Stop();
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
  record_->sink(UdpReceive());
  record_->sink(UdpReceive());
  ASSERT_TRUE(DrainUntil([this] {
    return LastIs(CounterStatus::kCounting) && updates_.back().table &&
           updates_.back().table->Find(UdpRow()).has_value();
  }));
  EXPECT_EQ(updates_.back().table->Find(UdpRow()).value_or(EndpointCounts{}).bytes_received,
            2 * kSize);
  EXPECT_EQ(updates_.back().events_lost, kLost);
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

TEST_F(NetworkCountingTest, StopCountingStopsTheSessionAndDeliversNothingMore) {
  const auto counting = Make();
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  counting->Stop();
  const std::size_t seen = updates_.size();
  ASSERT_TRUE(DrainUntil([this] { return RunsAlive() == 0; }));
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
  record_->sink(UdpReceive());
  Count(*counting);
  ASSERT_TRUE(DrainUntil([this] {
    return updates_.back().table && updates_.back().table->Find(UdpRow()).has_value();
  }));
  EXPECT_EQ(Starts(), 1);
  EXPECT_EQ(RunsAlive(), 1);
}

}  // namespace
}  // namespace qi::services::detail
