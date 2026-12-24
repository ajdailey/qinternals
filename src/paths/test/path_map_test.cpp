// PathMap over a fixed device table (every prefix kind, the rebuild rule, misses during a rebuild)
// and over this system (every drive letter round-trips, \SystemRoot, HKCU).

#include "qi/paths/path_map.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <semaphore>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/native/devices.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/result_value.h"
#include "qi/workers/workers.h"

namespace qi::paths {
namespace {

using test_support::ValueOf;

constexpr std::wstring_view kSid = L"S-1-5-21-1000-2000-3000-1001";
constexpr std::chrono::milliseconds kNever{std::chrono::hours(1)};
constexpr std::chrono::milliseconds kAlways{0};
constexpr std::chrono::milliseconds kBound{30000};
// How long a miss that does not wait for the rebuild has to return its wrong answer.
constexpr std::chrono::milliseconds kWindow{200};

// The table a FakeDeviceSource returns; a test changes it between reads.
struct FakeDevices {
  DeviceTable table;
  std::size_t reads = 0;
  bool blocks = false;  // Read waits until `go`.
  std::binary_semaphore reading{0};
  std::binary_semaphore go{0};
};

class FakeDeviceSource final : public DeviceSource {
 public:
  explicit FakeDeviceSource(std::shared_ptr<FakeDevices> devices) : devices_(std::move(devices)) {}

  [[nodiscard]] DeviceTable Read() override {
    ++devices_->reads;
    if (devices_->blocks) {
      devices_->reading.release();
      devices_->go.acquire();
    }
    return devices_->table;
  }

 private:
  std::shared_ptr<FakeDevices> devices_;
};

[[nodiscard]] std::shared_ptr<FakeDevices> MockDevices() {
  auto devices = std::make_shared<FakeDevices>();
  devices->table = DeviceTable{
      .drives = {native::DriveDevice{.letter = L'C', .target = L"\\Device\\HarddiskVolume3"},
                 native::DriveDevice{.letter = L'S', .target = L"\\??\\C:\\mock\\sub"},
                 native::DriveDevice{.letter = L'U', .target = L"\\??\\UNC\\srv\\share"},
                 native::DriveDevice{.letter = L'X', .target = L"\\??\\C:\\"},
                 native::DriveDevice{.letter = L'Z',
                                     .target = L"\\Device\\LanmanRedirector\\;Z:0000\\srv\\share"}},
      .windows_directory = L"C:\\Windows",
      .user_sid = std::wstring(kSid),
  };
  return devices;
}

[[nodiscard]] PathMap MockMap(const std::shared_ptr<FakeDevices>& devices,
                              std::chrono::milliseconds min_rebuild = kNever) {
  return PathMap(std::make_unique<FakeDeviceSource>(devices), min_rebuild);
}

TEST(PathMapTest, DisplaysEveryPrefixKind) {
  const PathMap map = MockMap(MockDevices());
  const std::wstring user = std::format(L"\\REGISTRY\\USER\\{}", kSid);
  const std::vector<std::pair<std::wstring, std::wstring>> cases = {
      {L"\\Device\\HarddiskVolume3\\Windows\\a.dll", L"C:\\Windows\\a.dll"},
      {L"\\Device\\HarddiskVolume3", L"C:"},
      {L"\\device\\harddiskvolume3\\x", L"C:\\x"},
      {L"\\Device\\HarddiskVolume30\\x", L"\\Device\\HarddiskVolume30\\x"},
      {L"\\Device\\Mup\\srv\\share\\f.txt", L"\\\\srv\\share\\f.txt"},
      {L"\\Device\\LanmanRedirector\\;Z:0000\\srv\\share\\f.txt", L"Z:\\f.txt"},
      {L"\\Device\\LanmanRedirector\\srv\\share", L"\\\\srv\\share"},
      {L"\\REGISTRY\\MACHINE\\SOFTWARE", L"HKLM\\SOFTWARE"},
      {user + L"\\Software\\mock", L"HKCU\\Software\\mock"},
      {user + L"_Classes\\.mock", L"HKCR\\.mock"},
      {L"\\REGISTRY\\USER\\S-1-5-18\\Software", L"HKU\\S-1-5-18\\Software"},
      {L"\\REGISTRY\\A\\{mock}", L"\\REGISTRY\\A\\{mock}"},
      {L"\\SystemRoot\\System32\\ntdll.dll", L"C:\\Windows\\System32\\ntdll.dll"},
      {L"\\??\\C:\\x", L"C:\\x"},
      {L"\\??\\UNC\\srv\\share", L"\\\\srv\\share"},
      {L"\\GLOBAL??\\C:\\x", L"C:\\x"},
      {L"\\??\\Volume{00000000-0000-0000-0000-000000000001}\\x",
       L"\\\\?\\Volume{00000000-0000-0000-0000-000000000001}\\x"},
  };
  for (const auto& [nt, display] : cases) {
    EXPECT_EQ(map.ToDisplay(nt), display) << nt;
    EXPECT_EQ(map.ToDisplay(nt, PathStyle::kNt), nt) << nt;
  }
}

TEST(PathMapTest, TranslatesWin32AndRegistryPathsToNt) {
  const PathMap map = MockMap(MockDevices());
  const std::wstring user = std::format(L"\\REGISTRY\\USER\\{}", kSid);
  const std::vector<std::pair<std::wstring, std::wstring>> cases = {
      {L"C:\\Windows\\a.dll", L"\\Device\\HarddiskVolume3\\Windows\\a.dll"},
      {L"c:", L"\\Device\\HarddiskVolume3"},
      {L"S:\\x.txt", L"\\Device\\HarddiskVolume3\\mock\\sub\\x.txt"},
      {L"U:\\f.txt", L"\\Device\\Mup\\srv\\share\\f.txt"},
      // A drive substituted for a root.
      {L"X:\\x.txt", L"\\Device\\HarddiskVolume3\\x.txt"},
      {L"X:", L"\\Device\\HarddiskVolume3"},
      {L"\\\\srv\\share\\f.txt", L"\\Device\\Mup\\srv\\share\\f.txt"},
      {L"\\\\?\\C:\\x", L"\\Device\\HarddiskVolume3\\x"},
      {L"\\\\?\\UNC\\srv\\share", L"\\Device\\Mup\\srv\\share"},
      {L"\\\\?\\Volume{00000000-0000-0000-0000-000000000001}\\x",
       L"\\??\\Volume{00000000-0000-0000-0000-000000000001}\\x"},
      {L"\\\\.\\PhysicalDrive0", L"\\??\\PhysicalDrive0"},
      {L"HKLM\\SOFTWARE", L"\\REGISTRY\\MACHINE\\SOFTWARE"},
      {L"HKCU\\Software", user + L"\\Software"},
      {L"HKCR\\.mock", user + L"_Classes\\.mock"},
      {L"HKU", L"\\REGISTRY\\USER"},
  };
  for (const auto& [win32, nt] : cases) {
    EXPECT_EQ(ValueOf(map.ToNt(win32)), nt) << win32;
  }
}

TEST(PathMapTest, RefusesUnknownDrivesAndRelativePaths) {
  const PathMap map = MockMap(MockDevices());
  const Result<std::wstring> unknown = map.ToNt(L"Q:\\x");
  ASSERT_FALSE(unknown);
  EXPECT_EQ(unknown.error().code(), static_cast<std::uint32_t>(ERROR_PATH_NOT_FOUND));
  for (const wchar_t* path : {L"relative\\x", L"HKXX\\x", L""}) {
    const Result<std::wstring> refused = map.ToNt(path);
    ASSERT_FALSE(refused) << path;
    EXPECT_EQ(refused.error().code(), static_cast<std::uint32_t>(ERROR_BAD_PATHNAME)) << path;
  }
}

TEST(PathMapTest, AMissRebuildsOnlyWhenTheIntervalHasPassed) {
  const std::shared_ptr<FakeDevices> devices = MockDevices();
  devices->table.drives.push_back(
      native::DriveDevice{.letter = L'D', .target = L"\\Device\\HarddiskVolume9"});
  const auto added = devices->table;
  devices->table.drives.pop_back();

  // Built just now with a one-hour interval: a miss does not rebuild.
  const PathMap waiting = MockMap(devices);
  devices->table = added;
  EXPECT_EQ(waiting.ToDisplay(L"\\Device\\HarddiskVolume9\\x"), L"\\Device\\HarddiskVolume9\\x");
  EXPECT_FALSE(waiting.ToNt(L"D:\\x"));
  EXPECT_EQ(waiting.rebuilds(), 0U);
  EXPECT_EQ(waiting.Devices().drives.size() + 1, added.drives.size());
  EXPECT_EQ(waiting.Devices().windows_directory, added.windows_directory);
  EXPECT_EQ(waiting.Devices().user_sid, added.user_sid);
  EXPECT_EQ(devices->reads, 1U);

  // A zero interval: the miss rebuilds and the retry finds the new drive.
  devices->table.drives.pop_back();
  const PathMap rebuilding = MockMap(devices, kAlways);
  devices->table = added;
  EXPECT_EQ(rebuilding.ToDisplay(L"\\Device\\HarddiskVolume9\\x"), L"D:\\x");
  EXPECT_EQ(rebuilding.rebuilds(), 1U);
  EXPECT_EQ(rebuilding.Devices().drives.size(), added.drives.size());
  EXPECT_EQ(ValueOf(rebuilding.ToNt(L"D:\\x")), L"\\Device\\HarddiskVolume9\\x");
  // A path no rebuild can map (not under \Device\) does not rebuild.
  EXPECT_EQ(rebuilding.ToDisplay(L"\\REGISTRY\\A\\x"), L"\\REGISTRY\\A\\x");
  EXPECT_EQ(rebuilding.rebuilds(), 1U);
}

// Two misses while another thread rebuilds the table wait for it and use it.
TEST(PathMapTest, AMissDuringARebuildUsesTheNewTable) {
  const std::shared_ptr<FakeDevices> devices = MockDevices();
  const PathMap map = MockMap(devices, kAlways);
  devices->table.drives.push_back(
      native::DriveDevice{.letter = L'D', .target = L"\\Device\\HarddiskVolume9"});
  devices->blocks = true;
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  std::wstring first;
  std::wstring display;
  std::optional<std::wstring> nt;
  static_cast<void>(
      workers.Submit(workers::Pool::kIo, L"first", [&map, &first](const std::stop_token& /*stop*/) {
        first = map.ToDisplay(L"\\Device\\HarddiskVolume9\\x");
      }));
  const bool reading = devices->reading.try_acquire_for(kBound);
  std::atomic<int> returned{0};
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"display",
                                   [&map, &display, &returned](const std::stop_token& /*stop*/) {
                                     display = map.ToDisplay(L"\\Device\\HarddiskVolume9\\x");
                                     ++returned;
                                   }));
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"nt",
                                   [&map, &nt, &returned](const std::stop_token& /*stop*/) {
                                     nt = ValueOf(map.ToNt(L"D:\\x"));
                                     ++returned;
                                   }));
  const auto until = std::chrono::steady_clock::now() + kWindow;
  while (returned.load() < 2 && std::chrono::steady_clock::now() < until) {
    std::this_thread::yield();
  }
  devices->blocks = false;
  devices->go.release();
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (returned.load() < 2 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  workers.Shutdown(workers::Trigger::kRunEnd);  // Joins the three.
  EXPECT_TRUE(reading);
  EXPECT_EQ(first, L"D:\\x");
  EXPECT_EQ(display, L"D:\\x");
  EXPECT_EQ(nt, L"\\Device\\HarddiskVolume9\\x");
  EXPECT_EQ(map.rebuilds(), 1U);
}

TEST(PathMapTest, EveryDriveLetterOfThisSystemRoundTrips) {
  const PathMap map(std::make_unique<SystemDeviceSource>());
  const std::vector<native::DriveDevice> drives = native::QueryDriveDevices();
  ASSERT_FALSE(drives.empty());
  std::set<std::wstring> seen_targets;
  std::size_t checked = 0;
  for (const native::DriveDevice& drive : drives) {
    // Two letters on one device display as the first; a substituted drive has a DOS target.
    if (!drive.target.starts_with(L"\\Device\\") || !seen_targets.insert(drive.target).second) {
      continue;
    }
    const std::wstring win32 = std::format(L"{}:\\qi-mock\\file.txt", drive.letter);
    const std::optional<std::wstring> nt = ValueOf(map.ToNt(win32));
    ASSERT_TRUE(nt) << win32;
    EXPECT_EQ(*nt, drive.target + L"\\qi-mock\\file.txt");
    EXPECT_EQ(map.ToDisplay(*nt), win32);
    ++checked;
  }
  EXPECT_GT(checked, 0U);
}

TEST(PathMapTest, SystemRootAndTheUserHiveMapOnThisSystem) {
  const PathMap map(std::make_unique<SystemDeviceSource>());
  const std::optional<std::wstring> windows = ValueOf(native::WindowsDirectory());
  const std::optional<std::wstring> sid = ValueOf(native::CurrentUserSidText());
  ASSERT_TRUE(windows && sid);
  EXPECT_EQ(map.ToDisplay(L"\\SystemRoot\\System32\\ntdll.dll"),
            *windows + L"\\System32\\ntdll.dll");
  EXPECT_EQ(map.ToDisplay(std::format(L"\\REGISTRY\\USER\\{}\\Software", *sid)), L"HKCU\\Software");
  EXPECT_EQ(map.ToDisplay(std::format(L"\\REGISTRY\\USER\\{}_Classes\\.txt", *sid)), L"HKCR\\.txt");
}

}  // namespace
}  // namespace qi::paths
