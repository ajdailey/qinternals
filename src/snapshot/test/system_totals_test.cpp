// The disk and network totals of a system snapshot over planted readings: the mean active time
// over the disks of both readings, and the hardware adapters' octets, each filter layer and
// virtual or loopback interface left out.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/values.h"
#include "qi/snapshot/sources.h"
#include "qi/snapshot/system_snapshotter.h"

namespace qi::snapshot {
namespace {

using native::AdapterReading;
using native::DiskReading;

constexpr std::int64_t kSecond = 10'000'000;  // 100 ns units.
constexpr std::uint32_t kEthernet = 6;
constexpr std::uint32_t kLoopback = 24;
constexpr std::uint64_t kHardwareLuid = 0x6000001000000;
constexpr std::uint64_t kFilterLuid = 0x6000002000000;
constexpr std::uint64_t kVirtualLuid = 0x6000003000000;
constexpr std::uint64_t kLoopbackLuid = 0x18000000000000;
constexpr std::uint64_t kSecondHardwareLuid = 0x47000004000000;
constexpr std::uint64_t kMegabyte = 1'000'000;
constexpr double kQuarter = 25.0;
constexpr double kHalf = 50.0;

[[nodiscard]] DiskReading Disk(std::wstring id, std::int64_t idle, std::int64_t query) {
  return DiskReading{.id = std::move(id), .idle_time = idle, .query_time = query};
}

[[nodiscard]] AdapterReading Hardware(std::uint64_t luid, std::uint64_t in, std::uint64_t out) {
  return AdapterReading{.luid = luid,
                        .in_octets = in,
                        .out_octets = out,
                        .type = kEthernet,
                        .up = true,
                        .connected = true,
                        .hardware = true,
                        .filter = false};
}

TEST(DiskActivePercentTest, TheMeanOfTheDisksInBoth) {
  const std::vector<DiskReading> before{Disk(L"disk0", 0, 0), Disk(L"disk1", 0, 0),
                                        Disk(L"gone", 0, 0)};
  // disk0 half idle, disk1 never idle; "new" is in one reading only.
  const std::vector<DiskReading> now{
      Disk(L"disk1", 0, kSecond), Disk(L"disk0", kSecond / 2, kSecond), Disk(L"new", 0, kSecond)};
  EXPECT_DOUBLE_EQ(DiskActivePercent(before, now).value_or(-1), (kHalf + 100.0) / 2);
}

TEST(DiskActivePercentTest, ADiskWhoseQueryTimeDidNotAdvanceIsLeftOut) {
  const std::vector<DiskReading> before{Disk(L"disk0", 0, kSecond), Disk(L"disk1", 0, 0)};
  const std::vector<DiskReading> now{Disk(L"disk0", 0, kSecond),
                                     Disk(L"disk1", 3 * kSecond / 4, kSecond)};
  EXPECT_DOUBLE_EQ(DiskActivePercent(before, now).value_or(-1), kQuarter);
  EXPECT_FALSE(DiskActivePercent({Disk(L"disk0", 0, kSecond)}, {Disk(L"disk0", 0, kSecond)}));
}

TEST(DiskActivePercentTest, IdleAboveTheQueryTimeReadsZeroAndIdleMovedBackIsLeftOut) {
  EXPECT_DOUBLE_EQ(DiskActivePercent({Disk(L"disk0", 0, 0)}, {Disk(L"disk0", 2 * kSecond, kSecond)})
                       .value_or(-1),
                   0.0);
  EXPECT_FALSE(DiskActivePercent({Disk(L"disk0", kSecond, 0)}, {Disk(L"disk0", 0, kSecond)}));
}

TEST(DiskActivePercentTest, NoDiskIsUnknown) {
  EXPECT_FALSE(DiskActivePercent({}, {}));
  EXPECT_FALSE(DiskActivePercent({Disk(L"disk0", 0, 0)}, {}));
}

TEST(NetworkBytesPerSecondTest, AHardwareAdapterCountsOnceBesideItsFilterLayers) {
  AdapterReading filter = Hardware(kFilterLuid, 0, 0);
  filter.filter = true;
  const std::vector<AdapterReading> before{Hardware(kHardwareLuid, 0, 0), filter};
  AdapterReading filter_now = Hardware(kFilterLuid, kMegabyte, kMegabyte);
  filter_now.filter = true;
  const std::vector<AdapterReading> now{Hardware(kHardwareLuid, kMegabyte, kMegabyte), filter_now};
  EXPECT_EQ(NetworkBytesPerSecond(before, now, 2.0), kMegabyte);
}

TEST(NetworkBytesPerSecondTest, VirtualLoopbackDisconnectedAndDownRowsAreLeftOut) {
  AdapterReading virtual_switch = Hardware(kVirtualLuid, kMegabyte, kMegabyte);
  virtual_switch.hardware = false;  // A Hyper-V vEthernet adapter: Ethernet, not hardware.
  AdapterReading loopback = Hardware(kLoopbackLuid, kMegabyte, kMegabyte);
  loopback.type = kLoopback;
  loopback.hardware = false;
  AdapterReading disconnected = Hardware(kSecondHardwareLuid, kMegabyte, kMegabyte);
  disconnected.connected = false;
  AdapterReading down = Hardware(kHardwareLuid, kMegabyte, kMegabyte);
  down.up = false;
  const std::vector<AdapterReading> before{
      Hardware(kVirtualLuid, 0, 0), Hardware(kLoopbackLuid, 0, 0),
      Hardware(kSecondHardwareLuid, 0, 0), Hardware(kHardwareLuid, 0, 0)};
  EXPECT_EQ(NetworkBytesPerSecond(before, {virtual_switch, loopback, disconnected, down}, 1.0), 0U);
}

TEST(NetworkBytesPerSecondTest, ACounterMovedBackIsLeftOutOfThatTick) {
  const std::vector<AdapterReading> before{Hardware(kHardwareLuid, kMegabyte, 0),
                                           Hardware(kSecondHardwareLuid, 0, 0)};
  // Counted, the row's deltas would wrap to 2 MB together.
  const std::vector<AdapterReading> now{Hardware(kHardwareLuid, 0, 3 * kMegabyte),
                                        Hardware(kSecondHardwareLuid, kMegabyte, 0)};
  EXPECT_EQ(NetworkBytesPerSecond(before, now, 1.0), kMegabyte);
}

TEST(NetworkBytesPerSecondTest, NoQualifyingRowIsZero) {
  EXPECT_EQ(NetworkBytesPerSecond({}, {Hardware(kHardwareLuid, kMegabyte, 0)}, 1.0), 0U)
      << "in one reading only";
  EXPECT_EQ(NetworkBytesPerSecond({}, {}, 1.0), 0U);
}

class PlantedDisks final : public DiskSource {
 public:
  explicit PlantedDisks(std::vector<std::vector<DiskReading>> reads) : reads_(std::move(reads)) {}
  [[nodiscard]] Result<std::vector<DiskReading>> Disks() override { return reads_.at(next_++); }

 private:
  std::vector<std::vector<DiskReading>> reads_;
  std::size_t next_ = 0;
};

class PlantedAdapters final : public AdapterSource {
 public:
  explicit PlantedAdapters(std::vector<std::vector<AdapterReading>> reads)
      : reads_(std::move(reads)) {}
  [[nodiscard]] Result<std::vector<AdapterReading>> Adapters() override {
    return reads_.at(next_++);
  }

 private:
  std::vector<std::vector<AdapterReading>> reads_;
  std::size_t next_ = 0;
};

TEST(SystemTotalsTest, TheSecondSnapshotCarriesBothTotals) {
  SystemSnapshotter snapshotter(
      std::make_unique<UnavailableProcessorSource>(L"mock reason"),
      std::make_unique<UnavailableSystemIoSource>(L"mock reason"),
      std::make_unique<PlantedDisks>(std::vector<std::vector<DiskReading>>{
          {Disk(L"disk0", 0, 0)}, {Disk(L"disk0", kSecond / 2, kSecond)}}),
      std::make_unique<PlantedAdapters>(std::vector<std::vector<AdapterReading>>{
          {Hardware(kHardwareLuid, 0, 0)}, {Hardware(kHardwareLuid, kMegabyte, 0)}}));
  const std::shared_ptr<const SystemSnapshot> first = snapshotter.Take(std::stop_token());
  EXPECT_FALSE(first->disk_active_percent);
  EXPECT_FALSE(first->network_bytes_per_second);
  const std::shared_ptr<const SystemSnapshot> second = snapshotter.Take(std::stop_token());
  EXPECT_DOUBLE_EQ(second->disk_active_percent.value_or(-1), kHalf);
  ASSERT_TRUE(second->network_bytes_per_second);
  EXPECT_GT(second->network_bytes_per_second.value_or(0), 0U);
}

TEST(SystemTotalsTest, AnUnavailableSourceLeavesItsTotalUnknown) {
  SystemSnapshotter snapshotter(std::make_unique<UnavailableProcessorSource>(L"mock reason"),
                                std::make_unique<UnavailableSystemIoSource>(L"mock reason"),
                                std::make_unique<UnavailableDiskSource>(L"mock reason"),
                                std::make_unique<UnavailableAdapterSource>(L"mock reason"));
  static_cast<void>(snapshotter.Take(std::stop_token()));
  const std::shared_ptr<const SystemSnapshot> second = snapshotter.Take(std::stop_token());
  ASSERT_FALSE(second->disks.has_value());
  EXPECT_EQ(second->disks.error().code(), kErrorNotSupported);
  EXPECT_FALSE(second->adapters.has_value());
  EXPECT_FALSE(second->disk_active_percent);
  EXPECT_FALSE(second->network_bytes_per_second);
}

}  // namespace
}  // namespace qi::snapshot
