// Admin lane: needs an elevated token. NetworkCounting over this system's Kernel-Network session:
// the bytes of a known loopback transfer, TCP over IPv4 and IPv6 and UDP over both, equal what was
// sent and received per connection, and add nothing to this process's traffic; one session across a
// hand-over between the two subscribers; no session of this process is left after the last Stop's
// posted stop, Workers' shutdown, a shutdown during the start (in a child process, which the
// shutdown ends) or a consumer that failed, nor a qi-etw-network thread after the last Stop and the
// shutdown.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "counter_source.h"
#include "counting.h"
#include "counting_admin.h"
#include "counting_shutdown_admin.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/kernel_network.h"
#include "qi/native/system_info.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/process_activity.h"
#include "qi/test_support/qi_threads.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

using native::testing::LoopbackSocket;

constexpr std::size_t kChunk = 16384;
constexpr std::size_t kChunks = 64;  // 1 MiB each way.
constexpr std::size_t kDatagram = 1000;
constexpr std::size_t kDatagrams = 100;
constexpr std::uint8_t kLoopbackNet = 127;

class NetworkCountersAdminTest : public CountingAdminTest<NetworkSessionKind> {
 public:
  NetworkCountersAdminTest() : CountingAdminTest(L"network") {}

  using CountingAdminTest::Count;
  void Count(NetworkCounting& counting) { Count(counting, CounterSubscriber::kNetworkList); }
  void StartCounting(NetworkCounting& counting) {
    CountingAdminTest::StartCounting(counting, CounterSubscriber::kNetworkList);
  }
  [[nodiscard]] std::optional<EndpointCounts> CountsOf(const snapshot::EndpointRow& row) const {
    if (!latest_ || !latest_->table) {
      return std::nullopt;
    }
    return latest_->table->Find(row);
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
  NetworkCounting counting(workers_, dispatcher_, log_, MakeNetworkCounterSource(workers_));
  StartCounting(counting);
  TcpTransfer(*this, false);
  UdpTransfer(*this, false);
  ExpectNoProcessBytes();
  EXPECT_EQ(latest_.value_or(CounterUpdate{}).events_lost, 0U);
}

TEST_F(NetworkCountersAdminTest, Ipv6LoopbackBytesCountByKeyAndNotInTheProcess) {
  NetworkCounting counting(workers_, dispatcher_, log_, MakeNetworkCounterSource(workers_));
  StartCounting(counting);
  TcpTransfer(*this, true);
  UdpTransfer(*this, true);
  ExpectNoProcessBytes();
  EXPECT_EQ(latest_.value_or(CounterUpdate{}).events_lost, 0U);
}

// The Processes tab hides and the Network tab shows in one dispatch: one session, started once.
TEST_F(NetworkCountersAdminTest, AHandOverKeepsOneSession) {
  auto source = std::make_unique<CountingSource<etw::NetworkEvent>>(
      MakeNetworkCounterSource(workers_), false);
  const CountingSource<etw::NetworkEvent>& counted = *source;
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
  NetworkCounting counting(workers_, dispatcher_, log_, MakeNetworkCounterSource(workers_));
  Count(counting);
  ASSERT_TRUE(DrainUntil([this] { return Is(CounterStatus::kCounting); }));
  counting.Stop(CounterSubscriber::kNetworkList);
  EXPECT_TRUE(SessionListed()) << "until the posted stop runs";
  static_cast<void>(dispatcher_.Drain());
  EXPECT_TRUE(SessionGone());
  EXPECT_TRUE(ConsumerThreadGone());
}

// The child of AShutdownDuringTheStartLeavesNoSession.
TEST(ShutdownDuringTheStartChild, DISABLED_StopsByName) {
  ShutDownDuringAStart<NetworkSessionKind>(
      L"network", [](workers::Workers& workers) { return MakeNetworkCounterSource(workers); });
}

TEST_F(NetworkCountersAdminTest, AShutdownDuringTheStartLeavesNoSession) {
  ExpectAChildsShutdownLeavesNoSession(*this, "network", L"ShutdownDuringTheStartChild");
}

TEST_F(NetworkCountersAdminTest, TheShutdownLeavesNoSessionAndNoConsumerThread) {
  NetworkCounting counting(workers_, dispatcher_, log_, MakeNetworkCounterSource(workers_));
  Count(counting);
  ASSERT_TRUE(DrainUntil([this] { return Is(CounterStatus::kCounting); }));
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_FALSE(SessionListed());
  EXPECT_TRUE(test_support::QiThreadsAfter(kAdminBound).empty());
}

TEST_F(NetworkCountersAdminTest, AFailedConsumerLeavesNoSession) {
  NetworkCounting counting(workers_, dispatcher_, log_,
                           std::make_unique<FailingConsumerSource<etw::NetworkEvent>>(
                               MakeNetworkCounterSource(workers_)));
  Count(counting);
  ASSERT_TRUE(DrainUntil([this] { return Is(CounterStatus::kUnavailable); }));
  EXPECT_EQ(latest_.value_or(CounterUpdate{}).error.value_or(Error::Win32(0, L"")).code(),
            kErrorOperationAborted);
  EXPECT_TRUE(SessionGone());
  EXPECT_EQ(log_.Count(L"WARN"), 1U);
}

}  // namespace
}  // namespace qi::services::detail
