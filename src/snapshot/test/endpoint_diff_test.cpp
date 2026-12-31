// Endpoint snapshots without the system: the diff key, an active close, state changes, a socket
// replaced under its key, two sockets under one key, UDP rows, failed tables, the owner join, and
// the address text, lookup, own-network and loopback rules.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "endpoint_join.h"
#include "qi/common/error.h"
#include "qi/native/endpoints.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {
namespace {

constexpr std::uint32_t kMockPid = 4242;
constexpr std::uint32_t kOtherPid = 4244;
constexpr std::uint16_t kLocalPort = 50000;
constexpr std::uint16_t kOtherLocalPort = 50001;
constexpr std::uint16_t kRemotePort = 443;
constexpr std::uint64_t kCreated = 1000;
constexpr std::uint64_t kLater = 2000;
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kMockScope = 5;
constexpr std::uint32_t kStateEstablished = 5;  // MIB_TCP_STATE_ESTAB
constexpr std::uint32_t kStateOutOfRange = 13;

[[nodiscard]] constexpr IpAddress V4(const std::array<std::uint8_t, 4>& bytes) {
  IpAddress address;
  std::ranges::copy(bytes, address.bytes.begin());
  return address;
}

// An IPv6 address from its eight words.
[[nodiscard]] constexpr IpAddress V6(std::initializer_list<std::uint16_t> words,
                                     std::uint32_t scope = 0) {
  constexpr unsigned kByteBits = 8;
  constexpr std::uint16_t kLowByte = 0xFF;
  IpAddress address{.ipv6 = true, .bytes = {}, .scope_id = scope};
  std::size_t i = 0;
  for (const std::uint16_t word : words) {
    address.bytes.at(i++) = static_cast<std::uint8_t>(word >> kByteBits);
    address.bytes.at(i++) = static_cast<std::uint8_t>(word & kLowByte);
  }
  return address;
}

constexpr IpAddress kLoopback = V4({127, 0, 0, 1});
constexpr IpAddress kTestNet = V4({192, 0, 2, 1});
constexpr IpAddress kAny = V4({0, 0, 0, 0});
constexpr IpAddress kLoopback6 = V6({0, 0, 0, 0, 0, 0, 0, 1});
constexpr IpAddress kTestNet6 = V6({0x2001, 0xDB8, 0, 0, 0, 0, 0, 1});  // 2001:db8::/32.

[[nodiscard]] ProcessRow Process(std::uint32_t pid, std::uint64_t created, std::wstring name) {
  ProcessRow process;
  process.key = {.pid = pid, .create_time = created};
  process.name = std::move(name);
  return process;
}

[[nodiscard]] EndpointRow Tcp(TcpState state) {
  EndpointRow row;
  row.protocol = Protocol::kTcp;
  row.local_address = kLoopback;
  row.local_port = kLocalPort;
  row.remote_address = kTestNet;
  row.remote_port = kRemotePort;
  row.state = state;
  row.pid = kMockPid;
  row.created = kCreated;
  return row;
}

// `row` of another PID.
[[nodiscard]] EndpointRow WithPid(EndpointRow row, std::uint32_t pid) {
  row.pid = pid;
  return row;
}

// `row` created at another time.
[[nodiscard]] EndpointRow CreatedAt(EndpointRow row, std::uint64_t created) {
  row.created = created;
  return row;
}

[[nodiscard]] EndpointRow Udp(std::uint16_t port) {
  EndpointRow row;
  row.protocol = Protocol::kUdp;
  row.local_address = kAny;
  row.local_port = port;
  row.pid = kMockPid;
  row.created = kCreated;
  return row;
}

[[nodiscard]] EndpointSnapshot SnapshotOf(std::vector<EndpointRow> rows) {
  EndpointSnapshot snapshot;
  std::ranges::sort(rows, {}, [](const EndpointRow& row) { return IdOf(row); });
  snapshot.rows = std::move(rows);
  return snapshot;
}

TEST(EndpointDiffTest, TheKeyHoldsAddressesPortsAndProtocol) {
  const EndpointRow row = Tcp(TcpState::kEstablished);
  EndpointRow other_state = row;
  other_state.state = TcpState::kCloseWait;
  EndpointRow other_port = row;
  other_port.remote_port = kLocalPort;
  EndpointRow other_protocol = row;
  other_protocol.protocol = Protocol::kUdp;
  EXPECT_EQ(KeyOf(row), KeyOf(other_state));
  EXPECT_NE(KeyOf(row), KeyOf(other_port));
  EXPECT_NE(KeyOf(row), KeyOf(other_protocol));
}

// Two processes can listen on, or bind UDP to, one address and port.
TEST(EndpointDiffTest, AListenerAndAUdpSocketKeepTheirPidInTheKey) {
  const EndpointRow listener = Tcp(TcpState::kListen);
  const EndpointRow other_listener = WithPid(listener, kOtherPid);
  EXPECT_NE(KeyOf(listener), KeyOf(other_listener));
  EXPECT_NE(KeyOf(Udp(kLocalPort)), KeyOf(WithPid(Udp(kLocalPort), kOtherPid)));

  const EndpointDiff diff = Diff(SnapshotOf({listener}), SnapshotOf({other_listener}));
  EXPECT_EQ(diff.added, std::vector<EndpointId>{IdOf(other_listener)});
  EXPECT_EQ(diff.closed, std::vector<EndpointId>{IdOf(listener)});
  EXPECT_TRUE(diff.changed.empty());
}

// Sockets sharing one address and port: known times pair with their equals, then unknown ones in
// order.
TEST(EndpointDiffTest, ManySocketsOfOneKeyPairInOrder) {
  constexpr std::uint64_t kSockets = 100'000;
  std::vector<EndpointRow> old_rows;
  std::vector<EndpointRow> new_rows;
  for (std::uint64_t i = 1; i <= kSockets; ++i) {
    old_rows.push_back(CreatedAt(Udp(kLocalPort), i));
    new_rows.push_back(CreatedAt(Udp(kLocalPort), i + 1));
  }
  const EndpointDiff moved = Diff(SnapshotOf(old_rows), SnapshotOf(new_rows));
  EXPECT_EQ(moved.added, std::vector<EndpointId>{IdOf(new_rows.back())});
  EXPECT_EQ(moved.closed, std::vector<EndpointId>{IdOf(old_rows.front())});
  new_rows.push_back(CreatedAt(Udp(kLocalPort), 0));
  const EndpointDiff unknown = Diff(SnapshotOf(old_rows), SnapshotOf(new_rows));
  EXPECT_EQ(unknown.added, moved.added) << "the unknown time takes the row that was left";
  EXPECT_TRUE(unknown.closed.empty());
}

// A connection's TIME_WAIT row reads PID 0 and creation time 0. Windows refuses a connection on a
// four-tuple in TIME_WAIT, so connections of two processes always differ in their addresses.
TEST(EndpointDiffTest, AConnectionsKeyHasNoPid) {
  const EndpointRow row = Tcp(TcpState::kEstablished);
  EXPECT_EQ(KeyOf(row), KeyOf(WithPid(row, kOtherPid)));
  EXPECT_EQ(KeyOf(row).pid, 0U);
  EndpointRow other_process = WithPid(row, kOtherPid);
  other_process.local_port = kOtherLocalPort;
  const EndpointDiff both = Diff(SnapshotOf({row}), SnapshotOf({row, other_process}));
  EXPECT_EQ(both.added, std::vector<EndpointId>{IdOf(other_process)});
  EXPECT_TRUE(both.closed.empty());
  EXPECT_TRUE(both.changed.empty());
}

void ExpectActiveCloseChanged(const EndpointRow& established) {
  EndpointRow closing = CreatedAt(WithPid(established, 0), 0);
  closing.state = TcpState::kTimeWait;
  const EndpointDiff diff = Diff(SnapshotOf({established}), SnapshotOf({closing}));
  EXPECT_EQ(diff.changed, std::vector<EndpointId>{IdOf(closing)});
  EXPECT_TRUE(diff.added.empty());
  EXPECT_TRUE(diff.closed.empty());
}

TEST(EndpointDiffTest, AnActiveCloseIsOneChangedRow) {
  {
    SCOPED_TRACE("IPv4");
    ExpectActiveCloseChanged(Tcp(TcpState::kEstablished));
  }
  EndpointRow v6 = Tcp(TcpState::kEstablished);
  v6.local_address = kLoopback6;
  v6.remote_address = kTestNet6;
  SCOPED_TRACE("IPv6");
  ExpectActiveCloseChanged(v6);
}

// A diff across more than TIME_WAIT's two minutes, such as a resume after a long pause.
TEST(EndpointDiffTest, ANewConnectionAfterTimeWaitIsClosedPlusNew) {
  const EndpointRow closing = CreatedAt(WithPid(Tcp(TcpState::kTimeWait), 0), 0);
  const EndpointRow reconnected = CreatedAt(Tcp(TcpState::kEstablished), kLater);
  EXPECT_EQ(KeyOf(closing), KeyOf(reconnected));
  const EndpointDiff diff = Diff(SnapshotOf({closing}), SnapshotOf({reconnected}));
  EXPECT_EQ(diff.closed, std::vector<EndpointId>{IdOf(closing)});
  EXPECT_EQ(diff.added, std::vector<EndpointId>{IdOf(reconnected)});
  EXPECT_TRUE(diff.changed.empty());
  // A TIME_WAIT row stays one socket while it stays in TIME_WAIT.
  EXPECT_TRUE(Diff(SnapshotOf({closing}), SnapshotOf({closing})).added.empty());
}

// Both creation times unknown: the first pass, which pairs equal times, follows the TIME_WAIT rule
// too.
TEST(EndpointDiffTest, ANewConnectionWithAnUnknownTimeAfterTimeWaitIsClosedPlusNew) {
  const EndpointRow closing = CreatedAt(WithPid(Tcp(TcpState::kTimeWait), 0), 0);
  const EndpointRow reconnected = CreatedAt(Tcp(TcpState::kEstablished), 0);
  const EndpointDiff diff = Diff(SnapshotOf({closing}), SnapshotOf({reconnected}));
  EXPECT_EQ(diff.closed, std::vector<EndpointId>{IdOf(closing)});
  EXPECT_EQ(diff.added, std::vector<EndpointId>{IdOf(reconnected)});
  EXPECT_TRUE(diff.changed.empty());
}

TEST(EndpointDiffTest, ATcpStateChangeIsAChangedRow) {
  const EndpointRow before = Tcp(TcpState::kEstablished);
  const EndpointRow after = Tcp(TcpState::kFinWait2);
  const EndpointDiff diff = Diff(SnapshotOf({before}), SnapshotOf({after}));
  EXPECT_TRUE(diff.added.empty());
  EXPECT_TRUE(diff.closed.empty());
  EXPECT_EQ(diff.changed, std::vector<EndpointId>{IdOf(after)});
  EXPECT_TRUE(Diff(SnapshotOf({before}), SnapshotOf({before})).changed.empty());
}

TEST(EndpointDiffTest, AnotherCreationTimeUnderOneKeyIsAnotherSocket) {
  const EndpointRow first = Tcp(TcpState::kListen);
  const EndpointRow reused = CreatedAt(Tcp(TcpState::kListen), kLater);
  const EndpointDiff diff = Diff(SnapshotOf({first}), SnapshotOf({reused}));
  EXPECT_EQ(diff.closed, std::vector<EndpointId>{IdOf(first)});
  EXPECT_EQ(diff.added, std::vector<EndpointId>{IdOf(reused)});
  EXPECT_TRUE(diff.changed.empty());
  // An unknown creation time does not tell two sockets apart.
  const EndpointRow unknown = CreatedAt(Tcp(TcpState::kListen), 0);
  EXPECT_TRUE(Diff(SnapshotOf({first}), SnapshotOf({unknown})).added.empty());
}

// Two UDP sockets sharing a port (SO_REUSEADDR): one key, two creation times.
TEST(EndpointDiffTest, TwoSocketsUnderOneKeyArePairedByCreationTime) {
  const EndpointRow first = Udp(kLocalPort);
  const EndpointRow second = CreatedAt(Udp(kLocalPort), kLater);
  EXPECT_EQ(KeyOf(first), KeyOf(second));
  const EndpointSnapshot both = SnapshotOf({first, second});
  EXPECT_EQ(both.rows, SnapshotOf({second, first}).rows);
  const EndpointDiff same = Diff(both, SnapshotOf({second, first}));
  EXPECT_TRUE(same.added.empty());
  EXPECT_TRUE(same.closed.empty());
  // Either one closing closes that one alone.
  const EndpointDiff first_gone = Diff(both, SnapshotOf({second}));
  EXPECT_EQ(first_gone.closed, std::vector<EndpointId>{IdOf(first)});
  EXPECT_TRUE(first_gone.added.empty());
  const EndpointDiff second_gone = Diff(both, SnapshotOf({first}));
  EXPECT_EQ(second_gone.closed, std::vector<EndpointId>{IdOf(second)});
  EXPECT_TRUE(second_gone.added.empty());
  // A row of unknown time pairs with one of them; the other is closed.
  const EndpointRow unknown_time = CreatedAt(Udp(kLocalPort), 0);
  const EndpointDiff unknown = Diff(both, SnapshotOf({unknown_time}));
  EXPECT_EQ(unknown.closed.size(), 1U);
  EXPECT_TRUE(unknown.added.empty());
  // An equal time pairs before an unknown one.
  const EndpointDiff equal_first = Diff(SnapshotOf({unknown_time, second}), SnapshotOf({second}));
  EXPECT_EQ(equal_first.closed, std::vector<EndpointId>{IdOf(unknown_time)});
}

TEST(EndpointDiffTest, UdpRowsAreNeverChanged) {
  const EndpointRow before = Udp(kLocalPort);
  EndpointRow after = before;
  after.service = L"MockService";
  after.process_name = L"mock.exe";
  const EndpointDiff diff = Diff(SnapshotOf({before}), SnapshotOf({after}));
  EXPECT_TRUE(diff.changed.empty());
  EXPECT_TRUE(diff.added.empty());
  EXPECT_TRUE(diff.closed.empty());
}

TEST(EndpointDiffTest, AFailedTableClosesAndAddsNothing) {
  EndpointSnapshot failed = SnapshotOf({Udp(kLocalPort)});
  failed.failures.push_back(
      {.family = EndpointFamily::kTcp4, .error = Error::Win32(kErrorAccessDenied, L"mock")});
  const EndpointSnapshot whole = SnapshotOf({Tcp(TcpState::kEstablished), Udp(kLocalPort)});
  EXPECT_TRUE(failed.Failed(EndpointFamily::kTcp4));
  EXPECT_FALSE(failed.Failed(EndpointFamily::kUdp4));
  const EndpointDiff lost = Diff(whole, failed);
  EXPECT_TRUE(lost.closed.empty());
  const EndpointDiff back = Diff(failed, whole);
  EXPECT_TRUE(back.added.empty());
  // The other tables still count.
  const EndpointDiff udp = Diff(failed, SnapshotOf({Udp(kRemotePort)}));
  EXPECT_EQ(udp.closed.size(), 1U);
  EXPECT_EQ(udp.added.size(), 1U);
}

TEST(EndpointJoinTest, TheOwnerIsTheNewestProcessCreatedBeforeTheSocket) {
  const std::vector<ProcessRow> processes{Process(kMockPid, kLater, L"later.exe"),
                                          Process(kMockPid, kCreated - 1, L"mock.exe"),
                                          Process(kOtherPid, kLater, L"other.exe")};
  std::vector<EndpointRow> rows{
      Tcp(TcpState::kEstablished), WithPid(Tcp(TcpState::kEstablished), kOtherPid),
      WithPid(Tcp(TcpState::kTimeWait), 0), CreatedAt(Tcp(TcpState::kEstablished), 0)};
  detail::JoinOwners(rows, processes);
  EXPECT_EQ(rows.at(0).process_name, L"mock.exe");
  EXPECT_FALSE(rows.at(0).owner_exited);
  // The process with that PID started after the socket: the socket's own process has exited.
  EXPECT_TRUE(rows.at(1).owner_exited);
  EXPECT_FALSE(rows.at(1).owner);
  EXPECT_FALSE(rows.at(2).owner);
  EXPECT_FALSE(rows.at(2).owner_exited);
  // Without a creation time, the newest process of the PID.
  EXPECT_EQ(rows.at(3).process_name, L"later.exe");
}

TEST(EndpointJoinTest, ARowTakesItsEntrysFields) {
  native::EndpointEntry entry;
  entry.family = native::EndpointFamily::kTcp6;
  entry.local = {.ipv6 = true, .address = kLoopback6.bytes, .scope_id = 0, .port = kLocalPort};
  entry.state = kStateEstablished;
  entry.pid = kMockPid;
  entry.create_time = kCreated;
  const EndpointRow row = detail::RowOf(entry);
  EXPECT_EQ(row.protocol, Protocol::kTcp);
  EXPECT_TRUE(row.local_address.ipv6);
  EXPECT_EQ(row.local_port, kLocalPort);
  EXPECT_EQ(row.state, TcpState::kEstablished);
  EXPECT_EQ(row.created, kCreated);
  entry.state = kStateOutOfRange;
  EXPECT_EQ(detail::RowOf(entry).state, TcpState::kNone);
  entry.family = native::EndpointFamily::kUdp6;
  entry.state = kStateEstablished;
  EXPECT_EQ(detail::RowOf(entry).protocol, Protocol::kUdp);
  EXPECT_EQ(detail::RowOf(entry).state, TcpState::kNone);
}

TEST(EndpointAddressTest, TextFollowsRfc5952) {
  EXPECT_EQ(AddressText(V4({192, 0, 2, 1})), L"192.0.2.1");
  EXPECT_EQ(AddressText(V6({0, 0, 0, 0, 0, 0, 0, 0})), L"::");
  EXPECT_EQ(AddressText(V6({0, 0, 0, 0, 0, 0, 0, 1})), L"::1");
  EXPECT_EQ(AddressText(V6({0x2001, 0xDB8, 0, 0, 0, 0, 0, 2})), L"2001:db8::2");
  EXPECT_EQ(AddressText(V6({0x2001, 0xDB8, 0, 1, 1, 1, 1, 1})), L"2001:db8:0:1:1:1:1:1");
  EXPECT_EQ(AddressText(V6({1, 0, 0, 2, 0, 0, 0, 3})), L"1:0:0:2::3");
  EXPECT_EQ(AddressText(V6({1, 0, 0, 2, 3, 0, 0, 4})), L"1::2:3:0:0:4");
  EXPECT_EQ(AddressText(V6({0xFE80, 0, 0, 0, 0, 0, 0, 1}, kMockScope)), L"fe80::1%5");
  EXPECT_EQ(AddressText(V6({0, 0, 0, 0, 0, 0xFFFF, 0xC000, 0x0201})), L"::ffff:192.0.2.1");
}

TEST(EndpointAddressTest, UnspecifiedAndLoopbackAddressesAreNeverLookedUp) {
  EXPECT_FALSE(IsLookedUp(V4({0, 0, 0, 0})));
  EXPECT_FALSE(IsLookedUp(V4({127, 0, 0, 1})));
  EXPECT_FALSE(IsLookedUp(V4({127, 1, 2, 3})));
  EXPECT_TRUE(IsLookedUp(V4({192, 0, 2, 1})));
  EXPECT_FALSE(IsLookedUp(V6({0, 0, 0, 0, 0, 0, 0, 0})));
  EXPECT_FALSE(IsLookedUp(V6({0, 0, 0, 0, 0, 0, 0, 1})));
  EXPECT_FALSE(IsLookedUp(V6({0, 0, 0, 0, 0, 0xFFFF, 0x7F00, 1})));
  EXPECT_TRUE(IsLookedUp(V6({0, 0, 0, 0, 0, 0xFFFF, 0xC000, 0x0201})));
  EXPECT_TRUE(IsLookedUp(V6({0x2001, 0xDB8, 0, 0, 0, 0, 0, 2})));
}

// Each range at its first and last address, and the addresses beside it.
TEST(EndpointAddressTest, TheOwnNetworkIsThePrivateAndLinkLocalRanges) {
  constexpr std::uint16_t kMax = 0xFFFF;
  for (const IpAddress& own :
       {V4({10, 0, 0, 0}), V4({10, 255, 255, 255}), V4({172, 16, 0, 0}), V4({172, 31, 255, 255}),
        V4({192, 168, 0, 0}), V4({192, 168, 255, 255}), V4({169, 254, 0, 0}),
        V4({169, 254, 255, 255}), V6({0xFC00, 0, 0, 0, 0, 0, 0, 0}),
        V6({0xFDFF, kMax, kMax, kMax, kMax, kMax, kMax, kMax}),
        V6({0xFE80, 0, 0, 0, 0, 0, 0, 0}, kMockScope),
        V6({0xFEBF, kMax, kMax, kMax, kMax, kMax, kMax, kMax})}) {
    EXPECT_TRUE(IsOwnNetwork(own)) << AddressText(own);
  }
  for (const IpAddress& other :
       {V4({9, 255, 255, 255}), V4({11, 0, 0, 0}), V4({172, 15, 255, 255}), V4({172, 32, 0, 0}),
        V4({192, 167, 255, 255}), V4({192, 169, 0, 0}), V4({169, 253, 255, 255}),
        V4({169, 255, 0, 0}), V6({0xFBFF, kMax, kMax, kMax, kMax, kMax, kMax, kMax}),
        V6({0xFE00, 0, 0, 0, 0, 0, 0, 0}), V6({0xFE7F, kMax, kMax, kMax, kMax, kMax, kMax, kMax}),
        V6({0xFEC0, 0, 0, 0, 0, 0, 0, 0}), V6({0x2001, 0xDB8, 0, 0, 0, 0, 0, 2})}) {
    EXPECT_FALSE(IsOwnNetwork(other)) << AddressText(other);
  }
}

TEST(EndpointAddressTest, SharedAddressSpaceIsNotTheOwnNetwork) {
  for (const IpAddress& address : {V4({100, 63, 255, 255}), V4({100, 64, 0, 0}),
                                   V4({100, 127, 255, 255}), V4({100, 128, 0, 0})}) {
    EXPECT_FALSE(IsOwnNetwork(address)) << AddressText(address);
  }
}

TEST(EndpointAddressTest, AnIpv4MappedAddressIsJudgedByItsIpv4Part) {
  EXPECT_TRUE(IsOwnNetwork(V6({0, 0, 0, 0, 0, 0xFFFF, 0x0A00, 0})));
  EXPECT_TRUE(IsOwnNetwork(V6({0, 0, 0, 0, 0, 0xFFFF, 0x0AFF, 0xFFFF})));
  EXPECT_FALSE(IsOwnNetwork(V6({0, 0, 0, 0, 0, 0xFFFF, 0x0B00, 0})));
  EXPECT_FALSE(IsOwnNetwork(V6({0, 0, 0, 0, 0, 0xFFFF, 0xC000, 0x0201})));
  // The same last words without the mapping's prefix.
  EXPECT_FALSE(IsOwnNetwork(V6({0, 0, 0, 0, 0, 0, 0x0A00, 1})));
}

TEST(EndpointAddressTest, LoopbackIsTheIpv4LoopbackNetAndColonColonOne) {
  EXPECT_TRUE(IsLoopback(V4({127, 0, 0, 1})));
  EXPECT_TRUE(IsLoopback(V4({127, 255, 255, 254})));
  EXPECT_FALSE(IsLoopback(V4({0, 0, 0, 0})));
  EXPECT_FALSE(IsLoopback(V4({10, 0, 0, 1})));
  EXPECT_TRUE(IsLoopback(V6({0, 0, 0, 0, 0, 0, 0, 1})));
  EXPECT_TRUE(IsLoopback(V6({0, 0, 0, 0, 0, 0xFFFF, 0x7F00, 1})));
  EXPECT_FALSE(IsLoopback(V6({0, 0, 0, 0, 0, 0, 0, 0})));
  EXPECT_FALSE(IsLoopback(V6({0, 0, 0, 0, 0, 0xFFFF, 0xC000, 0x0201})));
  EXPECT_FALSE(IsLoopback(V6({0x2001, 0xDB8, 0, 0, 0, 0, 0, 1})));
}

}  // namespace
}  // namespace qi::snapshot
