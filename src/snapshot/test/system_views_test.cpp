// System's user-mode views in the module snapshot, over fake sources: named views join the kernel
// drivers by base as mapped views, a view without a name is left out, and a failed view source
// leaves the drivers with views_failure set.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "fake_sources.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/map_file_rundown.h"
#include "qi/native/modules.h"
#include "qi/pe/pe_image.h"
#include "qi/snapshot/module_snapshot.h"
#include "qi/snapshot/module_snapshotter.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {
namespace {

constexpr std::uint32_t kErrorFileNotFound = 2;
constexpr std::uint64_t kDriverBase = 0xFFFFF80000000000;
constexpr std::uint64_t kLowView = 0x7FFE0000;
constexpr std::uint64_t kHighView = 0x7FFF0000;
constexpr std::uint64_t kViewBytes = 0x10000;

class TwoDrivers final : public KernelDriverList {
 public:
  [[nodiscard]] Result<std::vector<native::KernelDriver>> Read() override {
    return std::vector<native::KernelDriver>{
        {.base = kDriverBase, .path = L"\\SystemRoot\\system32\\ntoskrnl.exe"},
        {.base = kDriverBase + kViewBytes, .path = L"\\SystemRoot\\system32\\mock.sys"}};
  }
};

class NoHeaders final : public HeaderReader {
 public:
  [[nodiscard]] Result<pe::ImageHeaders> Read(const std::wstring& /*path*/) override {
    return std::unexpected(Error::Win32(kErrorFileNotFound, L"mock headers"));
  }
};

class PlantedViews final : public SystemViews {
 public:
  explicit PlantedViews(Result<std::vector<etw::MappedView>> views) : views_(std::move(views)) {}
  [[nodiscard]] Result<std::vector<etw::MappedView>> Read(
      const std::stop_token& /*stop*/) override {
    return views_;
  }

 private:
  Result<std::vector<etw::MappedView>> views_;
};

[[nodiscard]] ModuleSnapshot TakeSystem(std::unique_ptr<SystemViews> views) {
  ProcessRow system;
  system.key = ProcessKey{.pid = kSystemPid, .create_time = kFirstCreate};
  system.name = L"System";
  ModuleSnapshotter snapshotter(
      ModuleSources{.processes = std::make_unique<ListedProcesses>(std::vector<ProcessRow>{system}),
                    .opener = std::make_unique<FakeOpener>(std::make_shared<FakeSystem>()),
                    .loader = std::make_unique<RegionOnlyLoaderWalk>(L"mock"),
                    .image_flags = std::make_unique<UnavailableImageFlags>(L"mock"),
                    .drivers = std::make_unique<TwoDrivers>(),
                    .headers = std::make_unique<NoHeaders>(),
                    .system_views = std::move(views)});
  const Result<std::shared_ptr<const ModuleSnapshot>> taken =
      snapshotter.TakeModules(ModuleScope{}, std::stop_token());
  EXPECT_TRUE(taken.has_value());
  return taken ? **taken : ModuleSnapshot{};
}

TEST(SystemViewsTest, NamedViewsJoinTheDriversByBaseAndNamelessOnesAreLeftOut) {
  const ModuleSnapshot snapshot =
      TakeSystem(std::make_unique<PlantedViews>(std::vector<etw::MappedView>{
          {.pid = kSystemPid,
           .base = kHighView,
           .size = kViewBytes,
           .nt_path = L"\\Device\\HarddiskVolume9\\mock\\SysWOW64\\a.dll"},
          {.pid = kSystemPid, .base = 0x1000, .size = kViewBytes, .nt_path = {}},
          {.pid = kSystemPid,
           .base = kLowView,
           .size = kViewBytes,
           .nt_path = L"\\Device\\HarddiskVolume9\\mock\\System32\\a.dll"}}));
  ASSERT_EQ(snapshot.processes.size(), 1U);
  EXPECT_TRUE(snapshot.processes.front().views_failure.empty());
  ASSERT_EQ(snapshot.rows.size(), 4U);
  EXPECT_EQ(snapshot.rows.at(0).base, kLowView);
  EXPECT_EQ(snapshot.rows.at(1).base, kHighView);
  EXPECT_EQ(snapshot.rows.at(2).base, kDriverBase);
  for (std::size_t i = 0; i < 2; ++i) {
    const ModuleRow& view = snapshot.rows.at(i);
    EXPECT_EQ(view.kind, ModuleKind::kMapped);
    EXPECT_EQ(view.loader_reason, LoaderReason::kNotListed);
    EXPECT_EQ(view.size, kViewBytes);
    EXPECT_EQ(view.process.pid, kSystemPid);
  }
  EXPECT_EQ(snapshot.rows.at(0).nt_path, L"\\Device\\HarddiskVolume9\\mock\\System32\\a.dll");
}

TEST(SystemViewsTest, AFailedViewSourceKeepsTheDriversAndItsReason) {
  const ModuleSnapshot snapshot =
      TakeSystem(std::make_unique<UnavailableSystemViews>(L"administrator rights needed"));
  ASSERT_EQ(snapshot.processes.size(), 1U);
  EXPECT_TRUE(snapshot.processes.front().failure.empty());
  EXPECT_NE(snapshot.processes.front().views_failure.find(L"administrator rights needed"),
            std::wstring::npos);
  EXPECT_EQ(snapshot.rows.size(), 2U);
}

}  // namespace
}  // namespace qi::snapshot
