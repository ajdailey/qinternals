// ArrangeEndpoints over built snapshots: marks against the snapshot shown before, closed rows kept
// for one snapshot, two sockets under one key, the filter text, process and protocol switches, and
// a failed table.

#include "network_arrange.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/endpoints.h"
#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/endpoint_snapshotter.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/sources.h"

namespace qi::services {
namespace {

using snapshot::EndpointRow;
using snapshot::EndpointSnapshot;
using snapshot::IpAddress;
using snapshot::Protocol;
using snapshot::TcpState;

constexpr std::uint32_t kMockPid = 4242;
constexpr std::uint32_t kOtherPid = 4244;
constexpr std::uint16_t kListenPort = 8080;
constexpr std::uint16_t kClientPort = 50000;
constexpr std::uint16_t kRemotePort = 443;
constexpr std::uint16_t kUdpPort = 5353;
constexpr std::uint64_t kCreated = 1000;
constexpr std::uint64_t kLater = 2000;
constexpr std::uint32_t kErrorAccessDenied = 5;

[[nodiscard]] constexpr IpAddress V4(const std::array<std::uint8_t, 4>& bytes) {
  IpAddress address;
  std::ranges::copy(bytes, address.bytes.begin());
  return address;
}

constexpr IpAddress kAny = V4({0, 0, 0, 0});
constexpr IpAddress kLocal = V4({192, 0, 2, 10});
constexpr IpAddress kRemote = V4({198, 51, 100, 7});  // TEST-NET-2.

[[nodiscard]] EndpointRow Row(Protocol protocol, TcpState state, std::uint16_t local_port) {
  EndpointRow row;
  row.protocol = protocol;
  row.local_address = protocol == Protocol::kTcp && state != TcpState::kListen ? kLocal : kAny;
  row.local_port = local_port;
  if (protocol == Protocol::kTcp && state != TcpState::kListen) {
    row.remote_address = kRemote;
    row.remote_port = kRemotePort;
  }
  row.state = state;
  row.pid = kMockPid;
  row.created = kCreated;
  row.process_name = L"mockapp.exe";
  return row;
}

[[nodiscard]] std::shared_ptr<const EndpointSnapshot> SnapshotOf(std::vector<EndpointRow> rows) {
  auto snapshot = std::make_shared<EndpointSnapshot>();
  std::ranges::sort(rows, {}, [](const EndpointRow& row) { return snapshot::IdOf(row); });
  snapshot->rows = std::move(rows);
  return snapshot;
}

[[nodiscard]] NetworkRows Arranged(std::shared_ptr<const EndpointSnapshot> next,
                                   std::shared_ptr<const EndpointSnapshot> previous,
                                   NetworkFilter filter = {}) {
  return detail::ArrangeEndpoints(
      {.snapshot = std::move(next), .previous = std::move(previous), .filter = std::move(filter)});
}

[[nodiscard]] std::vector<EndpointMark> Marks(const NetworkRows& rows) {
  std::vector<EndpointMark> marks;
  std::ranges::transform(rows.rows, std::back_inserter(marks),
                         [](const ShownEndpoint& shown) { return shown.mark; });
  return marks;
}

[[nodiscard]] EndpointRow Listener() { return Row(Protocol::kTcp, TcpState::kListen, kListenPort); }

[[nodiscard]] EndpointRow Connection() {
  return Row(Protocol::kTcp, TcpState::kEstablished, kClientPort);
}

// A UDP socket of another process.
[[nodiscard]] EndpointRow Udp() {
  EndpointRow row = Row(Protocol::kUdp, TcpState::kNone, kUdpPort);
  row.pid = kOtherPid;
  row.process_name = L"other.exe";
  return row;
}

TEST(NetworkArrangeTest, WithoutAPreviousSnapshotNothingIsMarked) {
  const NetworkRows rows = Arranged(SnapshotOf({Listener(), Connection(), Udp()}), nullptr);
  EXPECT_EQ(rows.endpoints, 3U);
  EXPECT_EQ(Marks(rows), std::vector<EndpointMark>(3, EndpointMark::kNone));
  EXPECT_EQ(rows.added + rows.changed + rows.closed, 0U);
}

TEST(NetworkArrangeTest, NewChangedAndClosedRowsAreMarked) {
  EndpointRow closing = Connection();
  closing.state = TcpState::kCloseWait;
  const auto previous = SnapshotOf({Listener(), Connection(), Udp()});
  const NetworkRows rows = Arranged(
      SnapshotOf({closing, Row(Protocol::kTcp, TcpState::kListen, kRemotePort)}), previous);
  EXPECT_EQ(rows.endpoints, 2U);
  EXPECT_EQ(rows.added, 1U);
  EXPECT_EQ(rows.changed, 1U);
  EXPECT_EQ(rows.closed, 2U);
  ASSERT_EQ(rows.rows.size(), 4U);
  const auto mark_of = [&rows](std::uint16_t port, Protocol protocol) {
    const auto found = std::ranges::find_if(rows.rows, [port, protocol](const ShownEndpoint& row) {
      return row.row.local_port == port && row.row.protocol == protocol;
    });
    return found != rows.rows.end() ? found->mark : EndpointMark::kNone;
  };
  EXPECT_EQ(mark_of(kRemotePort, Protocol::kTcp), EndpointMark::kNew);
  EXPECT_EQ(mark_of(kClientPort, Protocol::kTcp), EndpointMark::kChanged);
  EXPECT_EQ(mark_of(kListenPort, Protocol::kTcp), EndpointMark::kClosed);
  EXPECT_EQ(mark_of(kUdpPort, Protocol::kUdp), EndpointMark::kClosed);
  EXPECT_TRUE(std::ranges::is_sorted(
      rows.rows, {}, [](const ShownEndpoint& row) { return snapshot::KeyOf(row.row); }));
}

// Two UDP sockets of one process sharing a port: one key, marked per socket.
TEST(NetworkArrangeTest, OneOfTwoSocketsUnderOneKeyClosing) {
  EndpointRow later = Udp();
  later.created = kLater;
  const auto both = SnapshotOf({later, Udp()});
  EXPECT_EQ(Marks(Arranged(SnapshotOf({Udp(), later}), both)),
            std::vector<EndpointMark>(2, EndpointMark::kNone));
  const NetworkRows rows = Arranged(SnapshotOf({later}), both);
  ASSERT_EQ(rows.rows.size(), 2U);
  EXPECT_EQ(rows.closed, 1U);
  EXPECT_EQ(rows.added, 0U);
  EXPECT_EQ(rows.rows.front().mark, EndpointMark::kClosed);
  EXPECT_EQ(rows.rows.front().row.created, kCreated);
  EXPECT_EQ(rows.rows.back().mark, EndpointMark::kNone);
  EXPECT_EQ(rows.rows.back().row.created, kLater);
}

// Two sockets of one key created in one clock tick share an id: each mark goes to one row.
TEST(NetworkArrangeTest, TwoSocketsWithOneCreationTime) {
  const auto one = SnapshotOf({Udp()});
  const auto both = SnapshotOf({Udp(), Udp()});
  const NetworkRows closing = Arranged(one, both);
  EXPECT_EQ(closing.closed, 1U);
  EXPECT_EQ(Marks(closing),
            (std::vector<EndpointMark>{EndpointMark::kClosed, EndpointMark::kNone}));
  const NetworkRows opening = Arranged(both, one);
  EXPECT_EQ(opening.added, 1U);
  EXPECT_EQ(std::ranges::count(Marks(opening), EndpointMark::kNew), 1);
  EXPECT_EQ(opening.endpoints, 2U);
}

TEST(NetworkArrangeTest, TheFilterAppliesToClosedRowsToo) {
  const auto previous = SnapshotOf({Listener(), Udp()});
  const auto next = SnapshotOf({Connection()});
  EXPECT_EQ(Marks(Arranged(next, previous, {.text = L"OTHER"})),
            std::vector<EndpointMark>{EndpointMark::kClosed});
  EXPECT_EQ(Arranged(next, previous, {.text = L"198.51.100"}).endpoints, 1U);
  EXPECT_EQ(Arranged(next, previous, {.text = L"8080"}).closed, 1U);
  EXPECT_EQ(Arranged(next, previous, {.pid = kOtherPid}).rows.size(), 1U);
  EXPECT_EQ(Arranged(next, previous, {.process = L"MockApp"}).rows.size(), 2U);
  EXPECT_EQ(Arranged(next, previous, {.process = L"app"}).rows.size(), 0U);
}

// The snapshotter gives a TIME_WAIT row the owner of the connection it follows.
// One TCP IPv4 table of `entries`; the other tables are empty.
class CarrySource final : public snapshot::EndpointSource {
 public:
  explicit CarrySource(std::shared_ptr<std::vector<native::EndpointEntry>> entries)
      : entries_(std::move(entries)) {}

  [[nodiscard]] Result<native::EndpointTable> Read(native::EndpointFamily family) override {
    native::EndpointTable table;
    if (family == native::EndpointFamily::kTcp4) {
      table.rows = *entries_;
    }
    return table;
  }
  [[nodiscard]] Result<native::OwnerModule> Owner(const native::EndpointEntry& /*entry*/) override {
    return native::OwnerModule{};
  }
  [[nodiscard]] Result<std::wstring> PortName(std::uint16_t /*port*/, bool /*udp*/) override {
    return std::wstring();
  }

 private:
  std::shared_ptr<std::vector<native::EndpointEntry>> entries_;
};

// kMockPid, mockapp.exe.
class MockProcessList final : public snapshot::ProcessList {
 public:
  [[nodiscard]] Result<snapshot::RawProcesses> Take(
      snapshot::ProcessHandleCache& /*handles*/) override {
    snapshot::RawProcesses processes;
    snapshot::ProcessRow row;
    row.key = {.pid = kMockPid, .create_time = 1};
    row.name = L"mockapp.exe";
    processes.rows.push_back(row);
    return processes;
  }
};

// Connection() as its table gives it: in TIME_WAIT, PID 0 and creation time 0.
[[nodiscard]] native::EndpointEntry ConnectionEntry(bool time_wait) {
  constexpr std::uint32_t kEstablished = 5;  // MIB_TCP_STATE_ESTAB
  constexpr std::uint32_t kTimeWait = 11;    // MIB_TCP_STATE_TIME_WAIT
  native::EndpointEntry entry;
  entry.family = native::EndpointFamily::kTcp4;
  std::ranges::copy(std::span(kLocal.bytes).first(4), entry.local.address.begin());
  entry.local.port = kClientPort;
  std::ranges::copy(std::span(kRemote.bytes).first(4), entry.remote.address.begin());
  entry.remote.port = kRemotePort;
  entry.state = time_wait ? kTimeWait : kEstablished;
  entry.pid = time_wait ? 0 : kMockPid;
  entry.create_time = time_wait ? 0 : kCreated;
  return entry;
}

// The TIME_WAIT row the snapshotter carries under its connection's process passes a PID or process
// filter as one changed row.
TEST(NetworkArrangeTest, AnActiveCloseStaysUnderAPidOrProcessFilter) {
  auto entries =
      std::make_shared<std::vector<native::EndpointEntry>>(std::vector{ConnectionEntry(false)});
  snapshot::EndpointSnapshotter snapshotter(std::make_unique<CarrySource>(entries),
                                            std::make_unique<MockProcessList>(),
                                            std::make_unique<snapshot::NativeProcessOpener>());
  const auto previous = snapshotter.Take(std::stop_token());
  *entries = {ConnectionEntry(true)};
  const auto next = snapshotter.Take(std::stop_token());
  ASSERT_TRUE(previous.has_value() && next.has_value());
  ASSERT_EQ((*next)->rows.size(), 1U);
  EXPECT_EQ((*next)->rows.front().state, TcpState::kTimeWait);
  for (const NetworkFilter& filter :
       {NetworkFilter{.pid = kMockPid}, NetworkFilter{.process = L"mockapp"}}) {
    const NetworkRows rows = Arranged(*next, *previous, filter);
    EXPECT_EQ(Marks(rows), std::vector<EndpointMark>{EndpointMark::kChanged});
    EXPECT_EQ(rows.closed, 0U);
  }
}

TEST(NetworkArrangeTest, TheProtocolAndListeningSwitches) {
  const auto snapshot = SnapshotOf({Listener(), Connection(), Udp()});
  EXPECT_EQ(Arranged(snapshot, nullptr, {.tcp = false}).rows.size(), 1U);
  EXPECT_EQ(Arranged(snapshot, nullptr, {.udp = false}).rows.size(), 2U);
  const NetworkRows connected = Arranged(snapshot, nullptr, {.listening = false});
  ASSERT_EQ(connected.rows.size(), 2U);
  EXPECT_TRUE(std::ranges::none_of(
      connected.rows, [](const ShownEndpoint& row) { return row.row.state == TcpState::kListen; }));
}

TEST(NetworkArrangeTest, AFailedTableShowsNoClosedRows) {
  auto failed = std::make_shared<EndpointSnapshot>(*SnapshotOf({Udp()}));
  failed->failures.push_back({.family = snapshot::EndpointFamily::kTcp4,
                              .error = Error::Win32(kErrorAccessDenied, L"mock")});
  const NetworkRows rows = Arranged(failed, SnapshotOf({Listener(), Connection(), Udp()}));
  EXPECT_EQ(rows.closed, 0U);
  EXPECT_EQ(Marks(rows), std::vector<EndpointMark>{EndpointMark::kNone});
}

}  // namespace
}  // namespace qi::services
