// Admin lane: needs an elevated token. NetworkCounting over this system's Kernel-Network session:
// the bytes of a known loopback transfer, TCP over IPv4 and IPv6 and UDP over both, equal what was
// sent and received, per connection and in this process's traffic; one session across a hand-over
// between the two subscribers; no session of this process is left after the last Stop's posted
// stop, Workers' shutdown, a shutdown during the start or a consumer that failed, nor a
// qi-etw-network thread after the last Stop and the shutdown.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "network_counting.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/session.h"
#include "qi/etw/session_name.h"
#include "qi/native/etw_calls.h"
#include "qi/native/system_info.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_counters_service.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/process_traffic.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

using native::testing::LoopbackSocket;
using std::chrono::milliseconds;

constexpr milliseconds kBound{30000};
constexpr milliseconds kPoll{50};
constexpr milliseconds kInterval{250};
constexpr std::uint64_t kGeneration = 3;
constexpr std::size_t kChunk = 16384;
constexpr std::size_t kChunks = 64;  // 1 MiB each way.
constexpr std::size_t kDatagram = 1000;
constexpr std::size_t kDatagrams = 100;
constexpr std::uint32_t kErrorOperationAborted = 995;
constexpr std::uint8_t kLoopbackNet = 127;
// How long a holding CountingSource keeps a start: past shutdown step 4's 1 s bound, within the
// join's.
constexpr milliseconds kHold{2500};

// The system source, counting its starts; with `hold`, a start keeps the attempt's lock for kHold
// after the session runs, as a slow StartTraceW does.
class CountingSource final : public CounterSource {
 public:
  CountingSource(workers::Workers& workers, bool hold)
      : system_(MakeSystemCounterSource(workers)), hold_(hold) {}

  bool Elevated() override { return system_->Elevated(); }
  Result<void> StopByName() override { return system_->StopByName(); }
  Result<std::unique_ptr<CounterRun>> Start(CounterSink sink, CounterEnded ended) override {
    Result<std::unique_ptr<CounterRun>> run = system_->Start(std::move(sink), std::move(ended));
    starts_.fetch_add(1);
    if (hold_) {
      std::this_thread::sleep_for(kHold);
    }
    return run;
  }
  [[nodiscard]] int starts() const noexcept { return starts_.load(); }

 private:
  std::unique_ptr<CounterSource> system_;
  bool hold_;
  std::atomic<int> starts_{0};
};

// The system source, whose consumer is reported failed as soon as the session runs.
class FailingConsumerSource final : public CounterSource {
 public:
  explicit FailingConsumerSource(workers::Workers& workers)
      : system_(MakeSystemCounterSource(workers)) {}

  bool Elevated() override { return system_->Elevated(); }
  Result<void> StopByName() override { return system_->StopByName(); }
  Result<std::unique_ptr<CounterRun>> Start(CounterSink sink, CounterEnded ended) override {
    Result<std::unique_ptr<CounterRun>> run = system_->Start(std::move(sink), ended);
    if (run) {
      ended(Error::Win32(kErrorOperationAborted, L"consumer failed in the test"));
    }
    return run;
  }

 private:
  std::unique_ptr<CounterSource> system_;
};

// Every member is public: the transfer helpers reach them.
class NetworkCountersAdminTest : public ::testing::Test {
 public:
  void SetUp() override {
    const Result<ProcessKey> self = etw::ThisProcessKey();
    ASSERT_TRUE(self.has_value());
    session_name_ = etw::SessionName(L"network", *self);
  }
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  void Count(NetworkCounting& counting,
             CounterSubscriber subscriber = CounterSubscriber::kNetworkList) {
    counting.Count(
        subscriber, kInterval, kGeneration,
        [this](std::uint64_t /*generation*/, const CounterUpdate& update) { latest_ = update; });
  }
  bool DrainUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      if (dispatcher_.WaitForPost(kPoll)) {
        static_cast<void>(dispatcher_.Drain());
      }
    }
    return done();
  }
  [[nodiscard]] bool Is(CounterStatus status) const {
    return latest_.has_value() && latest_->status == status;
  }
  [[nodiscard]] std::optional<EndpointCounts> CountsOf(const snapshot::EndpointRow& row) const {
    if (!latest_ || !latest_->table) {
      return std::nullopt;
    }
    return latest_->table->Find(row);
  }
  // How many sessions carry this process's network session name.
  [[nodiscard]] std::size_t SessionsListed() const {
    const Result<std::vector<std::wstring>> names = native::ListSessionNames();
    return names ? static_cast<std::size_t>(std::ranges::count(*names, session_name_)) : 0;
  }
  [[nodiscard]] bool SessionListed() const { return SessionsListed() != 0; }
  // Polls until this process's network session is gone, or the bound passes.
  [[nodiscard]] bool SessionGone() const {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (SessionListed() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(kPoll);
    }
    return !SessionListed();
  }
  // Polls until no qi-etw-network thread runs, or the bound passes. The pool and timer threads
  // run until Workers shuts down.
  [[nodiscard]] static bool ConsumerThreadGone() {
    const auto running = [] {
      return std::ranges::contains(test_support::QiThreadNames(), std::wstring(L"qi-etw-network"));
    };
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (running() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(kPoll);
    }
    return !running();
  }
  // Counts with the system source until the session runs.
  void StartCounting(NetworkCounting& counting) {
    Count(counting);
    ASSERT_TRUE(DrainUntil([this] { return latest_.has_value(); }));
    ASSERT_TRUE(Is(CounterStatus::kCounting))
        << (latest_ && latest_->error ? latest_->error->ToString() : std::wstring());
    EXPECT_TRUE(SessionListed());
  }
  // Waits for the counts of `row` to reach `bytes` each way; they must not pass it.
  void ExpectBytes(const snapshot::EndpointRow& row, std::uint64_t bytes) {
    EXPECT_TRUE(DrainUntil([&] {
      const std::optional<EndpointCounts> counts = CountsOf(row);
      return counts && counts->bytes_sent >= bytes && counts->bytes_received >= bytes;
    }));
    const std::optional<EndpointCounts> counts = CountsOf(row);
    ASSERT_TRUE(counts.has_value());
    EXPECT_EQ(counts.value_or(EndpointCounts{}).bytes_sent, bytes);
    EXPECT_EQ(counts.value_or(EndpointCounts{}).bytes_received, bytes);
  }
  // Waits for this process's traffic to reach `bytes` each way; it must not pass it.
  void ExpectProcessBytes(std::uint64_t bytes) {
    snapshot::TrafficCounts counts;
    EXPECT_TRUE(DrainUntil([&] {
      if (!latest_ || !latest_->table) {
        return false;
      }
      const auto& by_pid = latest_->table->traffic->by_pid;
      const auto found = by_pid.find(native::CurrentProcessId());
      counts = found != by_pid.end() ? found->second : snapshot::TrafficCounts{};
      return counts.bytes_sent >= bytes && counts.bytes_received >= bytes;
    }));
    EXPECT_EQ(counts.bytes_sent, bytes);
    EXPECT_EQ(counts.bytes_received, bytes);
  }

  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  test_support::ManualDispatcher dispatcher_;
  std::optional<CounterUpdate> latest_;
  std::wstring session_name_;
};

[[nodiscard]] snapshot::IpAddress Loopback(bool ipv6) {
  snapshot::IpAddress address;
  address.ipv6 = ipv6;
  if (ipv6) {
    address.bytes.back() = 1;
  } else {
    address.bytes = {kLoopbackNet, 0, 0, 1};
  }
  return address;
}

[[nodiscard]] snapshot::EndpointRow TcpRow(const LoopbackSocket& own, const LoopbackSocket& peer) {
  snapshot::EndpointRow row;
  row.protocol = snapshot::Protocol::kTcp;
  row.local_address = Loopback(own.ipv6());
  row.local_port = own.port();
  row.remote_address = Loopback(own.ipv6());
  row.remote_port = peer.port();
  row.state = snapshot::TcpState::kEstablished;
  return row;
}

[[nodiscard]] snapshot::EndpointRow UdpRow(const LoopbackSocket& own) {
  snapshot::EndpointRow row;
  row.protocol = snapshot::Protocol::kUdp;
  row.local_address = Loopback(own.ipv6());
  row.local_port = own.port();
  row.pid = native::CurrentProcessId();
  return row;
}

void TcpTransfer(NetworkCountersAdminTest& test, bool ipv6) {
  Result<LoopbackSocket> listener = LoopbackSocket::Listen(ipv6);
  if (!listener && ipv6) {
    GTEST_SKIP() << "::1 cannot bind: " << listener.error().ToString();
  }
  ASSERT_TRUE(listener.has_value()) << listener.error().ToString();
  Result<std::pair<LoopbackSocket, LoopbackSocket>> pair = LoopbackSocket::Connect(*listener);
  ASSERT_TRUE(pair.has_value()) << pair.error().ToString();
  const auto& [client, server] = *pair;
  const std::vector<std::byte> chunk(kChunk, std::byte{1});
  for (std::size_t i = 0; i < kChunks; ++i) {
    ASSERT_TRUE(client.SendAll(chunk).has_value());
    ASSERT_TRUE(server.ReceiveAll(kChunk).has_value());
    ASSERT_TRUE(server.SendAll(chunk).has_value());
    ASSERT_TRUE(client.ReceiveAll(kChunk).has_value());
  }
  test.ExpectBytes(TcpRow(client, server), kChunk * kChunks);
  test.ExpectBytes(TcpRow(server, client), kChunk * kChunks);
}

void UdpTransfer(NetworkCountersAdminTest& test, bool ipv6) {
  Result<LoopbackSocket> first = LoopbackSocket::BindUdp(ipv6);
  if (!first && ipv6) {
    GTEST_SKIP() << "::1 cannot bind: " << first.error().ToString();
  }
  Result<LoopbackSocket> second = LoopbackSocket::BindUdp(ipv6);
  ASSERT_TRUE(first.has_value() && second.has_value());
  const std::vector<std::byte> datagram(kDatagram, std::byte{1});
  for (std::size_t i = 0; i < kDatagrams; ++i) {
    ASSERT_TRUE(first->SendTo(*second, datagram).has_value());
    ASSERT_EQ(second->ReceiveFrom(kDatagram), kDatagram);
    ASSERT_TRUE(second->SendTo(*first, datagram).has_value());
    ASSERT_EQ(first->ReceiveFrom(kDatagram), kDatagram);
  }
  test.ExpectBytes(UdpRow(*first), kDatagram * kDatagrams);
  test.ExpectBytes(UdpRow(*second), kDatagram * kDatagrams);
}

// Both ends of each transfer are this process: its traffic is both transfers, each way.
constexpr std::uint64_t kProcessBytes = (2 * kChunk * kChunks) + (2 * kDatagram * kDatagrams);

TEST_F(NetworkCountersAdminTest, Ipv4BytesEqualAKnownLoopbackTransfer) {
  NetworkCounting counting(workers_, dispatcher_, log_, MakeSystemCounterSource(workers_));
  StartCounting(counting);
  TcpTransfer(*this, false);
  UdpTransfer(*this, false);
  ExpectProcessBytes(kProcessBytes);
  EXPECT_EQ(latest_.value_or(CounterUpdate{}).events_lost, 0U);
}

TEST_F(NetworkCountersAdminTest, Ipv6BytesEqualAKnownLoopbackTransfer) {
  NetworkCounting counting(workers_, dispatcher_, log_, MakeSystemCounterSource(workers_));
  StartCounting(counting);
  TcpTransfer(*this, true);
  UdpTransfer(*this, true);
  ExpectProcessBytes(kProcessBytes);
  EXPECT_EQ(latest_.value_or(CounterUpdate{}).events_lost, 0U);
}

// The Processes tab hides and the Network tab shows in one dispatch: one session, started once.
TEST_F(NetworkCountersAdminTest, AHandOverKeepsOneSession) {
  auto source = std::make_unique<CountingSource>(workers_, false);
  const CountingSource& counted = *source;
  NetworkCounting counting(workers_, dispatcher_, log_, std::move(source));
  Count(counting, CounterSubscriber::kProcessList);
  ASSERT_TRUE(DrainUntil([this] { return Is(CounterStatus::kCounting); }));
  counting.Stop(CounterSubscriber::kProcessList);
  latest_.reset();
  Count(counting);
  ASSERT_TRUE(DrainUntil([this] { return Is(CounterStatus::kCounting); }));
  EXPECT_EQ(counted.starts(), 1);
  EXPECT_EQ(SessionsListed(), 1U);
}

TEST_F(NetworkCountersAdminTest, TheLastStopLeavesNoSessionOnceItsTaskRuns) {
  NetworkCounting counting(workers_, dispatcher_, log_, MakeSystemCounterSource(workers_));
  Count(counting);
  ASSERT_TRUE(DrainUntil([this] { return Is(CounterStatus::kCounting); }));
  counting.Stop(CounterSubscriber::kNetworkList);
  EXPECT_TRUE(SessionListed()) << "until the posted stop runs";
  static_cast<void>(dispatcher_.Drain());
  EXPECT_TRUE(SessionGone());
  EXPECT_TRUE(ConsumerThreadGone());
}

// A quit while a start holds the attempt's lock: step 4 stops the session by name.
TEST_F(NetworkCountersAdminTest, AShutdownDuringTheStartLeavesNoSession) {
  NetworkCounting counting(workers_, dispatcher_, log_,
                           std::make_unique<CountingSource>(workers_, true));
  Count(counting);
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (!SessionListed() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  ASSERT_TRUE(SessionListed());
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_TRUE(SessionGone());
  EXPECT_EQ(log_.Count(L"WARN"), 1U) << "the stop by name";
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
}

TEST_F(NetworkCountersAdminTest, TheShutdownLeavesNoSessionAndNoConsumerThread) {
  NetworkCounting counting(workers_, dispatcher_, log_, MakeSystemCounterSource(workers_));
  Count(counting);
  ASSERT_TRUE(DrainUntil([this] { return Is(CounterStatus::kCounting); }));
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_FALSE(SessionListed());
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
}

TEST_F(NetworkCountersAdminTest, AFailedConsumerLeavesNoSession) {
  NetworkCounting counting(workers_, dispatcher_, log_,
                           std::make_unique<FailingConsumerSource>(workers_));
  Count(counting);
  ASSERT_TRUE(DrainUntil([this] { return Is(CounterStatus::kUnavailable); }));
  EXPECT_EQ(latest_.value_or(CounterUpdate{}).error.value_or(Error::Win32(0, L"")).code(),
            kErrorOperationAborted);
  EXPECT_TRUE(SessionGone());
  EXPECT_EQ(log_.Count(L"WARN"), 1U);
}

}  // namespace
}  // namespace qi::services::detail
