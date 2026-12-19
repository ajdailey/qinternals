// EndpointSnapshotter over a fake source: two sockets under one key come in creation order whatever
// order the table gives, each socket has its own owner lookup, kept while the socket stays, and a
// TIME_WAIT row takes the owner of the connection row it follows.

#include "qi/snapshot/endpoint_snapshotter.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/endpoints.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/sources.h"

namespace qi::snapshot {
namespace {

constexpr std::uint32_t kMockPid = 4242;
constexpr std::uint16_t kSharedPort = 5353;
constexpr std::uint64_t kCreated = 1000;
constexpr std::uint64_t kLater = 2000;
constexpr std::uint64_t kReused = 3000;
constexpr std::uint64_t kProcessCreated = 500;
constexpr std::uint8_t kLoopbackNet = 127;
constexpr std::uint16_t kClientPort = 50000;
constexpr std::uint16_t kServerPort = 443;
constexpr std::uint32_t kStateEstablished = 5;  // MIB_TCP_STATE_ESTAB
constexpr std::uint32_t kStateTimeWait = 11;    // MIB_TCP_STATE_TIME_WAIT

class NoProcesses final : public ProcessList {
 public:
  [[nodiscard]] Result<RawProcesses> Take(ProcessHandleCache& /*handles*/) override {
    return RawProcesses{};
  }
};

// One process: kMockPid, mockapp.exe.
class MockProcess final : public ProcessList {
 public:
  [[nodiscard]] Result<RawProcesses> Take(ProcessHandleCache& /*handles*/) override {
    RawProcesses processes;
    ProcessRow row;
    row.key = {.pid = kMockPid, .create_time = kProcessCreated};
    row.name = L"mockapp.exe";
    processes.rows.push_back(row);
    return processes;
  }
};

// Each table holds the entries of `entries` of its family. Counts the owner lookups.
class FakeSource final : public EndpointSource {
 public:
  explicit FakeSource(std::shared_ptr<std::vector<native::EndpointEntry>> entries,
                      std::shared_ptr<int> owners)
      : entries_(std::move(entries)), owners_(std::move(owners)) {}

  [[nodiscard]] Result<native::EndpointTable> Read(native::EndpointFamily family) override {
    native::EndpointTable table;
    for (const native::EndpointEntry& entry : *entries_) {
      if (entry.family == family) {
        table.rows.push_back(entry);
      }
    }
    return table;
  }
  [[nodiscard]] Result<native::OwnerModule> Owner(const native::EndpointEntry& /*entry*/) override {
    ++*owners_;
    return native::OwnerModule{.name = L"MockService"};
  }
  [[nodiscard]] Result<std::wstring> PortName(std::uint16_t /*port*/, bool /*udp*/) override {
    return std::wstring();
  }

 private:
  std::shared_ptr<std::vector<native::EndpointEntry>> entries_;
  std::shared_ptr<int> owners_;
};

[[nodiscard]] native::EndpointEntry SharedPortEntry(std::uint64_t created) {
  native::EndpointEntry entry;
  entry.family = native::EndpointFamily::kUdp4;
  entry.local.port = kSharedPort;
  entry.pid = kMockPid;
  entry.create_time = created;
  return entry;
}

TEST(EndpointSnapshotterTest, SocketsUnderOneKeyComeInCreationOrder) {
  auto udp4 = std::make_shared<std::vector<native::EndpointEntry>>(
      std::vector{SharedPortEntry(kLater), SharedPortEntry(kCreated)});
  auto owners = std::make_shared<int>(0);
  EndpointSnapshotter snapshotter(std::make_unique<FakeSource>(udp4, owners),
                                  std::make_unique<NoProcesses>(),
                                  std::make_unique<NativeProcessOpener>());
  const Result<std::shared_ptr<const EndpointSnapshot>> first = snapshotter.Take(std::stop_token());
  ASSERT_TRUE(first.has_value());
  ASSERT_EQ((*first)->rows.size(), 2U);
  EXPECT_EQ((*first)->rows.front().created, kCreated);
  EXPECT_EQ((*first)->rows.back().created, kLater);
  EXPECT_EQ(*owners, 2);

  *udp4 = {SharedPortEntry(kCreated), SharedPortEntry(kLater)};
  const Result<std::shared_ptr<const EndpointSnapshot>> second =
      snapshotter.Take(std::stop_token());
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ((*second)->rows, (*first)->rows);
  EXPECT_EQ(*owners, 2);
  const EndpointDiff diff = Diff(**first, **second);
  EXPECT_TRUE(diff.added.empty());
  EXPECT_TRUE(diff.closed.empty());

  // A socket opened later under the key has a lookup of its own.
  *udp4 = {SharedPortEntry(kCreated), SharedPortEntry(kReused)};
  ASSERT_TRUE(snapshotter.Take(std::stop_token()).has_value());
  EXPECT_EQ(*owners, 3);
}

// A TCP IPv4 connection row: kMockPid created at kCreated, or PID 0 and time 0 in TIME_WAIT.
[[nodiscard]] native::EndpointEntry ConnectionEntry(std::uint32_t state) {
  native::EndpointEntry entry;
  entry.family = native::EndpointFamily::kTcp4;
  entry.local = {
      .ipv6 = false, .address = {kLoopbackNet, 0, 0, 1}, .scope_id = 0, .port = kClientPort};
  entry.remote = {
      .ipv6 = false, .address = {kLoopbackNet, 0, 0, 1}, .scope_id = 0, .port = kServerPort};
  entry.state = state;
  const bool time_wait = state == kStateTimeWait;
  entry.pid = time_wait ? 0 : kMockPid;
  entry.create_time = time_wait ? 0 : kCreated;
  return entry;
}

[[nodiscard]] EndpointSnapshotter MockProcessSnapshotter(
    std::shared_ptr<std::vector<native::EndpointEntry>> entries) {
  return {std::make_unique<FakeSource>(std::move(entries), std::make_shared<int>(0)),
          std::make_unique<MockProcess>(), std::make_unique<NativeProcessOpener>()};
}

[[nodiscard]] EndpointRow OnlyRow(EndpointSnapshotter& snapshotter) {
  const Result<std::shared_ptr<const EndpointSnapshot>> snapshot =
      snapshotter.Take(std::stop_token());
  if (!snapshot || (*snapshot)->rows.size() != 1) {
    ADD_FAILURE() << "not one row";
    return {};
  }
  return (*snapshot)->rows.front();
}

TEST(EndpointSnapshotterTest, ATimeWaitRowTakesTheOwnerOfTheConnectionItFollows) {
  auto entries = std::make_shared<std::vector<native::EndpointEntry>>(
      std::vector{ConnectionEntry(kStateEstablished)});
  EndpointSnapshotter snapshotter = MockProcessSnapshotter(entries);
  const EndpointRow established = OnlyRow(snapshotter);
  EXPECT_EQ(established.process_name, L"mockapp.exe");
  EXPECT_EQ(established.service, L"MockService");

  *entries = {ConnectionEntry(kStateTimeWait)};
  const EndpointRow closing = OnlyRow(snapshotter);
  EXPECT_EQ(closing.state, TcpState::kTimeWait);
  EXPECT_EQ(closing.pid, kMockPid);
  EXPECT_EQ(closing.owner, established.owner);
  EXPECT_EQ(closing.process_name, L"mockapp.exe");
  EXPECT_EQ(closing.service, L"MockService");
  EXPECT_EQ(closing.created, 0U);
  // It keeps the owner while it stays in TIME_WAIT.
  EXPECT_EQ(OnlyRow(snapshotter).pid, kMockPid);
}

TEST(EndpointSnapshotterTest, ATimeWaitRowWithNoEarlierRowHasPidZero) {
  auto entries = std::make_shared<std::vector<native::EndpointEntry>>(
      std::vector{ConnectionEntry(kStateTimeWait)});
  EndpointSnapshotter snapshotter = MockProcessSnapshotter(entries);
  const EndpointRow closing = OnlyRow(snapshotter);
  EXPECT_EQ(closing.pid, 0U);
  EXPECT_TRUE(closing.process_name.empty());
  EXPECT_TRUE(closing.service.empty());
}

}  // namespace
}  // namespace qi::snapshot
