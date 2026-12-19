// The endpoint tables, owner lookup and service names on this system. Every socket binds a loopback
// address with an ephemeral port; no test needs administrator rights or the network.

#include "qi/native/endpoints.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "qi/native/testing/loopback_sockets.h"
#include "qi/native/text.h"

namespace qi::native {
namespace {

using testing::LoopbackSocket;

// More than the 409 IPv4 TCP rows (160 bytes each) that kFirstEndpointBuffer (64 KiB) holds.
constexpr std::size_t kListeners = 1000;
// A first buffer that cannot hold the table: the read must grow it.
constexpr std::size_t kSmallBuffer = 64;
constexpr std::uint32_t kListenState = 2;  // MIB_TCP_STATE_LISTEN
constexpr std::array<std::uint8_t, kIpAddressBytes> kLoopback4{127, 0, 0, 1};
constexpr std::uint16_t kHttp = 80;
constexpr std::uint16_t kDomain = 53;

[[nodiscard]] bool OwnLoopbackListener(const EndpointEntry& entry) {
  return entry.pid == GetCurrentProcessId() && entry.state == kListenState && !entry.local.ipv6 &&
         entry.local.address == kLoopback4;
}

TEST(EndpointsTest, OneTableListsAThousandListenersThroughAGrownBuffer) {
  std::vector<LoopbackSocket> listeners;
  listeners.reserve(kListeners);
  for (std::size_t i = 0; i < kListeners; ++i) {
    Result<LoopbackSocket> listener = LoopbackSocket::Listen(false);
    ASSERT_TRUE(listener) << listener.error().ToString();
    listeners.push_back(*std::move(listener));
  }
  const Result<EndpointTable> table = ReadEndpointTable(EndpointFamily::kTcp4, kSmallBuffer);
  ASSERT_TRUE(table) << table.error().ToString();
  EXPECT_GT(table->calls, 1U);
  std::set<std::uint16_t> found;
  for (const EndpointEntry& entry : table->rows) {
    if (OwnLoopbackListener(entry)) {
      found.insert(entry.local.port);
    }
  }
  for (const LoopbackSocket& listener : listeners) {
    EXPECT_TRUE(found.contains(listener.port())) << listener.port();
  }
  EXPECT_EQ(found.size(), kListeners);
}

TEST(EndpointsTest, TheOwnerOfAListenerIsThisProgram) {
  Result<LoopbackSocket> listener = LoopbackSocket::Listen(false);
  ASSERT_TRUE(listener) << listener.error().ToString();
  const Result<EndpointTable> table = ReadEndpointTable(EndpointFamily::kTcp4);
  ASSERT_TRUE(table) << table.error().ToString();
  const auto row = std::ranges::find_if(table->rows, [&listener](const EndpointEntry& entry) {
    return OwnLoopbackListener(entry) && entry.local.port == listener->port();
  });
  ASSERT_NE(row, table->rows.end());
  EXPECT_NE(row->create_time, 0U);
  const Result<OwnerModule> owner = ReadOwnerModule(*row);
  ASSERT_TRUE(owner) << owner.error().ToString();
  EXPECT_TRUE(EqualsIgnoringCase(owner->name, L"qi_native_test.exe")) << owner->name;
  EXPECT_TRUE(owner->path.ends_with(owner->name)) << owner->path;
}

TEST(EndpointsTest, AUdpSocketIsInItsTable) {
  Result<LoopbackSocket> bound = LoopbackSocket::BindUdp(false);
  ASSERT_TRUE(bound) << bound.error().ToString();
  const Result<EndpointTable> table = ReadEndpointTable(EndpointFamily::kUdp4);
  ASSERT_TRUE(table) << table.error().ToString();
  EXPECT_TRUE(std::ranges::any_of(table->rows, [&bound](const EndpointEntry& entry) {
    return entry.pid == GetCurrentProcessId() && entry.local.port == bound->port() &&
           entry.state == 0;
  }));
}

TEST(EndpointsTest, PortNamesComeFromTheServicesDatabase) {
  const Result<Winsock> winsock = Winsock::Start();
  ASSERT_TRUE(winsock) << winsock.error().ToString();
  const Result<std::wstring> http = PortServiceName(kHttp, false);
  ASSERT_TRUE(http) << http.error().ToString();
  EXPECT_EQ(*http, L"http");
  const Result<std::wstring> domain = PortServiceName(kDomain, true);
  ASSERT_TRUE(domain) << domain.error().ToString();
  EXPECT_EQ(*domain, L"domain");
}

}  // namespace
}  // namespace qi::native
