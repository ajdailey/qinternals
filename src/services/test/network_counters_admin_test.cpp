// Admin lane: needs an elevated token. NetworkCounting over this system's Kernel-Network session:
// the bytes of a known loopback transfer, TCP over IPv4 and IPv6 and UDP over both, equal what was
// sent and received per connection, and add nothing to this process's traffic; one session across a
// hand-over between the two subscribers; no session of this process is left after the last Stop's
// posted stop, Workers' shutdown, a shutdown during the start (in a child process, which the
// shutdown ends) or a consumer that failed, nor a qi-etw-network thread after the last Stop and the
// shutdown.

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
#include "qi/native/performance_clock.h"
#include "qi/native/system_info.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_counters_service.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/process_traffic.h"
#include "qi/test_support/child_process.h"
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
// The shutdown-during-the-start child: its join bound, and how long its CountingSource holds the
// start, past that bound plus step 4's 1 s lock bound.
constexpr milliseconds kChildJoinBound{500};
constexpr milliseconds kHold{5000};
constexpr milliseconds kChildBound{60000};

// The system source, counting its starts; with `hold`, a start keeps the attempt's lock for kHold
// after the session runs, as a slow StartTraceW does. Each stop by name writes "stop by name <n>"
// to stderr, for the parent of a child that the shutdown ends.
class CountingSource final : public CounterSource {
 public:
  CountingSource(workers::Workers& workers, bool hold)
      : system_(MakeSystemCounterSource(workers)), hold_(hold) {}

  bool Elevated() override { return system_->Elevated(); }
  native::PerformanceClock Clock() override { return system_->Clock(); }
  Result<void> StopByName() override {
    Result<void> stopped = system_->StopByName();
    std::fputws(std::format(L"stop by name {}\n", stops_by_name_.fetch_add(1) + 1).c_str(), stderr);
    std::fflush(stderr);
    return stopped;
  }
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
  std::atomic<int> stops_by_name_{0};
};

// The system source, whose consumer is reported failed as soon as the session runs.
class FailingConsumerSource final : public CounterSource {
 public:
  explicit FailingConsumerSource(workers::Workers& workers)
      : system_(MakeSystemCounterSource(workers)) {}

  bool Elevated() override { return system_->Elevated(); }
  native::PerformanceClock Clock() override { return system_->Clock(); }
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
  // This process's traffic in the latest table, which holds the transfers' counts by key: none.
  void ExpectNoProcessBytes() {
    const std::shared_ptr<const NetworkCounterTable> table =
        latest_ ? latest_->table : std::shared_ptr<const NetworkCounterTable>();
    ASSERT_NE(table, nullptr);
    const auto& by_pid = table->traffic->by_pid;
    const auto found = by_pid.find(native::CurrentProcessId());
    const snapshot::TrafficCounts counts =
        found != by_pid.end() ? found->second : snapshot::TrafficCounts{};
    EXPECT_EQ(counts.bytes_sent, 0U);
    EXPECT_EQ(counts.bytes_received, 0U);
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

// Loopback traffic counts by key and not in the process's traffic, as Task Manager's Network column
// leaves it out.
TEST_F(NetworkCountersAdminTest, Ipv4LoopbackBytesCountByKeyAndNotInTheProcess) {
  NetworkCounting counting(workers_, dispatcher_, log_, MakeSystemCounterSource(workers_));
  StartCounting(counting);
  TcpTransfer(*this, false);
  UdpTransfer(*this, false);
  ExpectNoProcessBytes();
  EXPECT_EQ(latest_.value_or(CounterUpdate{}).events_lost, 0U);
}

TEST_F(NetworkCountersAdminTest, Ipv6LoopbackBytesCountByKeyAndNotInTheProcess) {
  NetworkCounting counting(workers_, dispatcher_, log_, MakeSystemCounterSource(workers_));
  StartCounting(counting);
  TcpTransfer(*this, true);
  UdpTransfer(*this, true);
  ExpectNoProcessBytes();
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

// Child: a quit while a start holds the attempt's lock past the 500 ms join. The shutdown reports
// the start's thread, step 4 stops the session by name, and the process ends with
// kShutdownIncompleteExitCode.
TEST(ShutdownDuringTheStartChild, DISABLED_StopsByName) {
  test_support::RecordingLogSink log(true);
  workers::Workers workers({.join_bound = kChildJoinBound}, log);
  test_support::ManualDispatcher dispatcher;
  const Result<ProcessKey> self = etw::ThisProcessKey();
  ASSERT_TRUE(self.has_value());
  const std::wstring name = etw::SessionName(L"network", *self);
  std::fputws(std::format(L"counted session {}\n", name).c_str(), stderr);
  std::fflush(stderr);
  NetworkCounting counting(workers, dispatcher, log,
                           std::make_unique<CountingSource>(workers, true));
  counting.Count(CounterSubscriber::kNetworkList, kInterval, kGeneration,
                 [](std::uint64_t /*generation*/, const CounterUpdate& /*update*/) {});
  const auto listed = [&name] {
    const Result<std::vector<std::wstring>> names = native::ListSessionNames();
    return names && std::ranges::contains(*names, name);
  };
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (!listed() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  ASSERT_TRUE(listed());
  workers.Shutdown(workers::Trigger::kWindowClose);
  ADD_FAILURE() << "the shutdown returned";
}

// The text after `prefix` to the end of its line in `output`; empty when `prefix` is missing.
[[nodiscard]] std::string ValueAfter(const std::string& output, const std::string& prefix) {
  const std::size_t at = output.find(prefix);
  if (at == std::string::npos) {
    return {};
  }
  const std::size_t begin = at + prefix.size();
  return output.substr(begin, output.find('\n', begin) - begin);
}

[[nodiscard]] std::size_t Occurrences(const std::string& output, const std::string& text) {
  std::size_t count = 0;
  for (std::size_t at = output.find(text); at != std::string::npos;
       at = output.find(text, at + text.size())) {
    ++count;
  }
  return count;
}

TEST_F(NetworkCountersAdminTest, AShutdownDuringTheStartLeavesNoSession) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"ShutdownDuringTheStartChild", L"StopsByName"),
      kChildBound);
  ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
  const std::string& output = child->output;
  EXPECT_EQ(child->exit_code, workers::kShutdownIncompleteExitCode) << output;
  std::string name = ValueAfter(output, "counted session ");
  if (name.ends_with('\r')) {
    name.pop_back();
  }
  ASSERT_EQ(name.rfind("QInternals-network-", 0), 0U) << output;
  session_name_.assign(name.begin(), name.end());  // ASCII.
  // The start's thread, and any join task waiting on the attempt's lock.
  EXPECT_GE(Occurrences(output, "WARN shutdown: qi-io-"), 1U) << output;
  EXPECT_EQ(Occurrences(output, "stop by name "), 1U) << output;
  EXPECT_EQ(Occurrences(output,
                        "WARN network counters: a session call has not returned; stop by "
                        "name: done"),
            1U)
      << output;
  EXPECT_TRUE(SessionGone());
  // A child that failed or timed out leaves its session, and no later run's name matches it.
  if (SessionListed()) {
    const Result<void> stopped = native::StopSessionByName(session_name_);
    ADD_FAILURE() << "the child's session was left; stop by name: "
                  << ::testing::PrintToString(stopped ? std::wstring(L"done")
                                                      : stopped.error().ToString());
  }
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
