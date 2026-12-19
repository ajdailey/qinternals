// EndpointSnapshotter over a fake source: two sockets under one key come in creation order whatever
// order the table gives, and each socket has its own owner lookup, kept while the socket stays.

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
#include "qi/snapshot/sources.h"

namespace qi::snapshot {
namespace {

constexpr std::uint32_t kMockPid = 4242;
constexpr std::uint16_t kSharedPort = 5353;
constexpr std::uint64_t kCreated = 1000;
constexpr std::uint64_t kLater = 2000;
constexpr std::uint64_t kReused = 3000;

class NoProcesses final : public ProcessList {
 public:
  [[nodiscard]] Result<RawProcesses> Take(ProcessHandleCache& /*handles*/) override {
    return RawProcesses{};
  }
};

// The UDP IPv4 table holds `udp4`; the others are empty. Counts the owner lookups.
class FakeSource final : public EndpointSource {
 public:
  explicit FakeSource(std::shared_ptr<std::vector<native::EndpointEntry>> udp4,
                      std::shared_ptr<int> owners)
      : udp4_(std::move(udp4)), owners_(std::move(owners)) {}

  [[nodiscard]] Result<native::EndpointTable> Read(native::EndpointFamily family) override {
    native::EndpointTable table;
    if (family == native::EndpointFamily::kUdp4) {
      table.rows = *udp4_;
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
  std::shared_ptr<std::vector<native::EndpointEntry>> udp4_;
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

}  // namespace
}  // namespace qi::snapshot
