// The disk and adapter sources on this system, unelevated: a disk's query time advances between
// two reads and no disk handle stays open after a read; the interface table has the software
// loopback row, which the network total leaves out, and a hardware row that counts.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <thread>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/values.h"
#include "qi/snapshot/sources.h"
#include "qi/snapshot/system_snapshotter.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/recording_log_sink.h"

namespace qi::snapshot {
namespace {

constexpr std::chrono::milliseconds kBound{5000};
constexpr std::chrono::milliseconds kPoll{20};
constexpr std::uint32_t kSoftwareLoopback = 24;
constexpr std::uint64_t kMegabyte = 1'000'000;

// Whether some disk of `later` has a query time past its time in `earlier`.
[[nodiscard]] bool AnyAdvanced(const std::vector<native::DiskReading>& earlier,
                               const std::vector<native::DiskReading>& later) {
  return std::ranges::any_of(later, [&earlier](const native::DiskReading& disk) {
    const auto found = std::ranges::find(earlier, disk.id, &native::DiskReading::id);
    return found != earlier.end() && disk.query_time > found->query_time;
  });
}

TEST(SystemTotalsLiveTest, ADiskQueryTimeAdvancesAndEachReadClosesItsHandles) {
  test_support::RecordingLogSink log;
  {
    NativeDiskSource warm(log);  // The device API keeps a binding after its first call.
    const Result<std::vector<native::DiskReading>> warmed = warm.Disks();
    ASSERT_TRUE(warmed.has_value()) << warmed.error().ToString();
  }
  const test_support::HandleCountGuard guard;
  {
    NativeDiskSource disks(log);
    const Result<std::vector<native::DiskReading>> first = disks.Disks();
    ASSERT_TRUE(first.has_value()) << first.error().ToString();
    ASSERT_FALSE(first->empty()) << "no physical disk read";
    EXPECT_EQ(guard.Delta(), 0) << "a disk handle open after the read";
    bool advanced = false;
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (!advanced && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(kPoll);
      const Result<std::vector<native::DiskReading>> later = disks.Disks();
      ASSERT_TRUE(later.has_value()) << later.error().ToString();
      advanced = AnyAdvanced(*first, *later);
    }
    EXPECT_TRUE(advanced);
  }
  EXPECT_EQ(guard.Delta(), 0);
  EXPECT_TRUE(log.Lines().empty()) << "no failure to log";
}

TEST(SystemTotalsLiveTest, TheLoopbackInterfaceIsLeftOutOfTheNetworkTotal) {
  test_support::RecordingLogSink log;
  NativeAdapterSource adapters(log);
  const Result<std::vector<native::AdapterReading>> before = adapters.Adapters();
  ASSERT_TRUE(before.has_value()) << before.error().ToString();
  std::vector<native::AdapterReading> after = *before;
  const auto loopback = std::ranges::find(after, kSoftwareLoopback, &native::AdapterReading::type);
  ASSERT_NE(loopback, after.end());
  loopback->in_octets += kMegabyte;
  loopback->out_octets += kMegabyte;
  EXPECT_EQ(NetworkBytesPerSecond(*before, after, 1.0), 0U);
}

// A host that runs the tests has a connected hardware adapter (assumed for the hosted runners'
// Hyper-V adapter), so a flag read wrong for every row fails here.
TEST(SystemTotalsLiveTest, AConnectedHardwareInterfaceCountsInTheNetworkTotal) {
  test_support::RecordingLogSink log;
  NativeAdapterSource adapters(log);
  const Result<std::vector<native::AdapterReading>> before = adapters.Adapters();
  ASSERT_TRUE(before.has_value()) << before.error().ToString();
  std::vector<native::AdapterReading> after = *before;
  const auto counted = std::ranges::find_if(after, [](const native::AdapterReading& row) {
    return row.up && row.connected && row.hardware && !row.filter;
  });
  ASSERT_NE(counted, after.end()) << "no row up, connected, hardware and not a filter";
  counted->in_octets += kMegabyte;
  counted->out_octets += kMegabyte;
  EXPECT_EQ(NetworkBytesPerSecond(*before, after, 1.0), 2 * kMegabyte);
}

}  // namespace
}  // namespace qi::snapshot
