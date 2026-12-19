// ArrangeEndpoints' sort: a column either way, equal rows in key order, and the counter columns
// from the request's counts with an uncounted row first.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "network_arrange.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/network_columns.h"

namespace qi::services {
namespace {

using snapshot::EndpointRow;
using snapshot::NetworkColumn;

constexpr std::uint64_t kFewBytes = 10;
constexpr std::uint64_t kManyBytes = 5000;
constexpr std::uint32_t kLowPid = 10;
constexpr std::uint32_t kMiddlePid = 20;
constexpr std::uint32_t kHighPid = 30;

struct MockSocket {
  std::uint16_t port = 0;
  std::uint32_t pid = 0;
  std::wstring name;
};

// A UDP socket of `mock`.
[[nodiscard]] EndpointRow Socket(const MockSocket& mock) {
  EndpointRow row;
  row.protocol = snapshot::Protocol::kUdp;
  row.local_port = mock.port;
  row.pid = mock.pid;
  row.process_name = mock.name;
  return row;
}

[[nodiscard]] std::vector<std::uint16_t> Ports(const NetworkRows& rows) {
  std::vector<std::uint16_t> ports;
  ports.reserve(rows.rows.size());
  for (const ShownEndpoint& shown : rows.rows) {
    ports.push_back(shown.row.local_port);
  }
  return ports;
}

class NetworkOrderTest : public ::testing::Test {
 public:
  NetworkOrderTest() {
    auto taken = std::make_shared<snapshot::EndpointSnapshot>();
    // In key order: by port.
    taken->rows = {Socket({.port = 1, .pid = kHighPid, .name = L"b.exe"}),
                   Socket({.port = 2, .pid = kLowPid, .name = L"A.exe"}),
                   Socket({.port = 3, .pid = kMiddlePid, .name = L"b.exe"})};
    snapshot_ = std::move(taken);
  }

  [[nodiscard]] NetworkRows Sorted(std::optional<NetworkOrder> order,
                                   std::shared_ptr<const NetworkCounterTable> counters = {}) {
    return detail::ArrangeEndpoints({.snapshot = snapshot_,
                                     .previous = nullptr,
                                     .filter = {},
                                     .order = order,
                                     .counters = std::move(counters)});
  }

  std::shared_ptr<const snapshot::EndpointSnapshot> snapshot_;
};

TEST_F(NetworkOrderTest, WithoutAnOrderTheRowsAreInKeyOrder) {
  EXPECT_EQ(Ports(Sorted(std::nullopt)), (std::vector<std::uint16_t>{1, 2, 3}));
}

TEST_F(NetworkOrderTest, AColumnSortsEitherWay) {
  EXPECT_EQ(Ports(Sorted(NetworkOrder{.column = NetworkColumn::kPid})),
            (std::vector<std::uint16_t>{2, 3, 1}));
  EXPECT_EQ(Ports(Sorted(NetworkOrder{.column = NetworkColumn::kPid, .descending = true})),
            (std::vector<std::uint16_t>{1, 3, 2}));
}

TEST_F(NetworkOrderTest, EqualRowsKeepTheKeyOrderEitherWay) {
  // Without case: A.exe, then the two b.exe in key order.
  EXPECT_EQ(Ports(Sorted(NetworkOrder{.column = NetworkColumn::kProcess})),
            (std::vector<std::uint16_t>{2, 1, 3}));
  EXPECT_EQ(Ports(Sorted(NetworkOrder{.column = NetworkColumn::kProcess, .descending = true})),
            (std::vector<std::uint16_t>{1, 3, 2}));
}

TEST_F(NetworkOrderTest, ACounterColumnReadsTheCountsWithAnUncountedRowFirst) {
  auto counters = std::make_shared<NetworkCounterTable>();
  const auto count = [&counters](const EndpointRow& row, std::uint64_t sent) {
    counters->counts[*CounterKeyOf(row)] = EndpointCounts{.bytes_sent = sent};
  };
  count(snapshot_->rows.at(0), kManyBytes);
  count(snapshot_->rows.at(2), kFewBytes);
  EXPECT_EQ(Ports(Sorted(NetworkOrder{.column = NetworkColumn::kSent}, counters)),
            (std::vector<std::uint16_t>{2, 3, 1}));
  EXPECT_EQ(Ports(Sorted(NetworkOrder{.column = NetworkColumn::kSent})),
            (std::vector<std::uint16_t>{1, 2, 3}))
      << "no counts: every row uncounted, in key order";
}

}  // namespace
}  // namespace qi::services
