// DiskCounters over a scripted DiskDevices: when the disks are listed, which disks a read reports,
// and a failed listing. The Windows reads and their handles are in SystemTotalsLiveTest
// (src/snapshot).

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/system_totals.h"
#include "qi/native/values.h"

namespace qi::native {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::chrono::seconds kTick{1};
constexpr int kReads = 5;

// What a ScriptedDisks lists and reads, and the calls it received.
struct DiskScript {
  std::vector<std::wstring> present;
  std::set<std::wstring> failing;  // Fail every read.
  bool list_fails = false;
  int lists = 0;
  std::map<std::wstring, int> reads;
};

class ScriptedDisks final : public DiskDevices {
 public:
  explicit ScriptedDisks(DiskScript& script) : script_(script) {}

  [[nodiscard]] Result<std::vector<std::wstring>> List() override {
    ++script_.lists;
    if (script_.list_fails) {
      return std::unexpected(Error::Win32(kErrorAccessDenied, L"mock listing"));
    }
    return script_.present;
  }
  [[nodiscard]] std::optional<DiskReading> Read(const std::wstring& path) override {
    const int count = ++script_.reads[path];
    if (script_.failing.contains(path)) {
      return std::nullopt;
    }
    return DiskReading{.id = path, .idle_time = count, .query_time = count};
  }

 private:
  DiskScript& script_;
};

[[nodiscard]] std::vector<std::wstring> Ids(const Result<std::vector<DiskReading>>& readings) {
  std::vector<std::wstring> ids;
  if (readings) {
    for (const DiskReading& reading : *readings) {
      ids.push_back(reading.id);
    }
  }
  return ids;
}

const std::chrono::steady_clock::time_point kStart{};

TEST(DiskCountersTest, AFailingDiskIsLeftOutAndStartsNoListing) {
  DiskScript script;
  script.present = {L"disk-a", L"card-slot"};
  script.failing = {L"card-slot"};
  DiskCounters counters(std::make_unique<ScriptedDisks>(script));
  for (int tick = 0; tick < kReads; ++tick) {
    const Result<std::vector<DiskReading>> readings = counters.Read(kStart + tick * kTick);
    ASSERT_TRUE(readings.has_value()) << readings.error().ToString();
    EXPECT_EQ(Ids(readings), std::vector<std::wstring>{L"disk-a"});
  }
  EXPECT_EQ(script.lists, 1);
  EXPECT_EQ(script.reads[L"card-slot"], kReads) << "tried on every read";
  EXPECT_EQ(script.reads[L"disk-a"], kReads);
}

TEST(DiskCountersTest, TheDisksAreListedAgainAfterTheRelistInterval) {
  DiskScript script;
  script.present = {L"disk-a"};
  DiskCounters counters(std::make_unique<ScriptedDisks>(script));
  EXPECT_EQ(Ids(counters.Read(kStart)), std::vector<std::wstring>{L"disk-a"});
  script.present = {L"disk-a", L"usb-disk"};
  EXPECT_EQ(Ids(counters.Read(kStart + kDiskRelist - kTick)), std::vector<std::wstring>{L"disk-a"});
  EXPECT_EQ(script.lists, 1);
  EXPECT_EQ(Ids(counters.Read(kStart + kDiskRelist)),
            (std::vector<std::wstring>{L"disk-a", L"usb-disk"}));
  EXPECT_EQ(script.lists, 2);
  script.present = {L"disk-a"};
  EXPECT_EQ(Ids(counters.Read(kStart + 2 * kDiskRelist)), std::vector<std::wstring>{L"disk-a"})
      << "a removed disk goes at the next listing";
}

TEST(DiskCountersTest, AFailedListingIsTheErrorAndTheNextReadListsAgain) {
  DiskScript script;
  script.present = {L"disk-a"};
  script.list_fails = true;
  DiskCounters counters(std::make_unique<ScriptedDisks>(script));
  const Result<std::vector<DiskReading>> failed = counters.Read(kStart);
  ASSERT_FALSE(failed.has_value());
  EXPECT_NE(failed.error().ToString().find(L"mock listing"), std::wstring::npos);
  script.list_fails = false;
  EXPECT_EQ(Ids(counters.Read(kStart + kTick)), std::vector<std::wstring>{L"disk-a"});
  EXPECT_EQ(script.lists, 2);
}

}  // namespace
}  // namespace qi::native
