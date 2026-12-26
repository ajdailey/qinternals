// The module sources against this process and its children: the loader lists (with an unlinked
// module, a cycle and a WOW64 child), the region walk with a mapped data view, the image flags of
// an image-resource mapping, the kernel driver list, and the process flags.

#include "qi/native/modules.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cwctype>
#include <expected>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "layouts/wow64_check.h"
#include "process_info.h"
#include "qi/native/devices.h"
#include "qi/native/process_image.h"
#include "qi/native/processes.h"
#include "qi/native/system_calls.h"
#include "qi/native/testing/module_fixtures.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

// The fixture DLL qi_add_test_dll builds next to the test executable.
constexpr std::wstring_view kFixtureDll = L"qi_fixture_plain.dll";
constexpr std::uint64_t kFourGiB = std::uint64_t{1} << 32U;

[[nodiscard]] std::uint64_t BaseOf(const void* address) {
  return static_cast<std::uint64_t>(std::bit_cast<std::uintptr_t>(address));
}

[[nodiscard]] ProcessHandle OpenSelf(ProcessAccess access) {
  Result<ProcessHandle> handle = ProcessHandle::Open(GetCurrentProcessId(), access);
  EXPECT_TRUE(handle) << handle.error().ToString();
  return handle ? *std::move(handle) : ProcessHandle::Current();
}

[[nodiscard]] bool Lists(const LoaderModuleList& list, std::uint64_t base) {
  return std::ranges::find(list.modules, base, &LoaderModule::base) != list.modules.end();
}

[[nodiscard]] const MappedRegion* RegionAt(const std::vector<MappedRegion>& regions,
                                           std::uint64_t base) {
  const auto found = std::ranges::find(regions, base, &MappedRegion::base);
  return found != regions.end() ? &*found : nullptr;
}

[[nodiscard]] std::filesystem::path SystemDirectory() {
  std::wstring directory(MAX_PATH, L'\0');
  directory.resize(GetSystemDirectoryW(directory.data(), static_cast<UINT>(directory.size())));
  return directory;
}

TEST(ModulesTest, ReadsThisProcessLoaderList) {
  const LoaderLists lists =
      ReadLoaderLists(OpenSelf(ProcessAccess::kQueryLimitedAndVmRead), DirectCalls());
  ASSERT_TRUE(lists.native) << lists.native.error().ToString();
  EXPECT_FALSE(lists.wow64.has_value());
  EXPECT_EQ(lists.native->end, LoaderListEnd::kComplete);
  ASSERT_FALSE(lists.native->modules.empty());
  EXPECT_EQ(lists.native->modules.front().base, BaseOf(GetModuleHandleW(nullptr)));
  const std::uint64_t ntdll = BaseOf(GetModuleHandleW(L"ntdll.dll"));
  EXPECT_TRUE(Lists(*lists.native, ntdll));
  // A 64-bit process maps ntdll above 4 GiB: the base keeps its full width (P4 L1).
  EXPECT_GT(ntdll, kFourGiB);
}

TEST(ModulesTest, TheRegionWalkFindsImagesAndAMappedDataView) {
  const test_support::ScopedTempDir directory;
  const std::filesystem::path data = directory.path() / L"mock_data.bin";
  std::ofstream(data, std::ios::binary) << "mock data";
  wil::unique_mapview_ptr<void> view;
  {
    const wil::unique_hfile file(CreateFileW(data.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(file);
    const wil::unique_handle mapping(
        CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
    ASSERT_TRUE(mapping);
    view.reset(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0));
    ASSERT_TRUE(view);
  }
  // The file and mapping handles are closed: only the view holds the file.
  const Result<MappedRegionList> regions =
      ReadMappedRegions(OpenSelf(ProcessAccess::kQueryLimited).get(), std::stop_token());
  ASSERT_TRUE(regions) << regions.error().ToString();
  const MappedRegion* image = RegionAt(regions->regions, BaseOf(GetModuleHandleW(nullptr)));
  ASSERT_NE(image, nullptr);
  EXPECT_EQ(image->kind, RegionKind::kImage);
  const Result<std::wstring> path = ModuleFileName(nullptr);
  ASSERT_TRUE(path);
  EXPECT_TRUE(EqualsIgnoringCase(FileNamePart(image->nt_name), FileNamePart(*path)));
  const MappedRegion* mapped = RegionAt(regions->regions, BaseOf(view.get()));
  ASSERT_NE(mapped, nullptr);
  EXPECT_EQ(mapped->kind, RegionKind::kMapped);
  EXPECT_TRUE(EqualsIgnoringCase(FileNamePart(mapped->nt_name), L"mock_data.bin"));
}

// The file mapped at a base now, by its NT path; none at an address with no file.
TEST(ModulesTest, TheMappedFileNameIsReadAtABase) {
  const ProcessHandle self = OpenSelf(ProcessAccess::kQueryLimited);
  const Result<std::wstring> image =
      QueryMappedFileName(self.get(), BaseOf(GetModuleHandleW(nullptr)));
  ASSERT_TRUE(image) << image.error().ToString();
  EXPECT_TRUE(image->starts_with(L"\\Device\\")) << *image;
  const Result<std::wstring> none = QueryMappedFileName(self.get(), 0);
  ASSERT_FALSE(none);
  EXPECT_EQ(none.error().code(), static_cast<std::uint32_t>(ERROR_FILE_NOT_FOUND));
}

// The process flags decode on this build: this process is neither secure nor ending.
TEST(ProcessImageTest, ThisProcessIsNeitherSecureNorEnding) {
  const ProcessHandle self = OpenSelf(ProcessAccess::kQueryLimited);
  const Result<ProcessFlags> flags = QueryProcessFlags(self.get());
  ASSERT_TRUE(flags) << flags.error().ToString();
  EXPECT_FALSE(flags->secure);
  EXPECT_FALSE(flags->deleting);
}

// The volume of the Windows folder is listed, fixed.
TEST(DevicesTest, TheSystemVolumeIsListed) {
  const std::vector<DriveDevice> drives = QueryDriveDevices();
  const std::wstring windows = SystemDirectory().wstring();
  const auto drive = std::ranges::find(drives, static_cast<wchar_t>(std::towupper(windows.front())),
                                       &DriveDevice::letter);
  ASSERT_NE(drive, drives.end());
  const std::vector<VolumeDevice> volumes = QueryVolumeDevices();
  const auto volume = std::ranges::find(volumes, drive->target, &VolumeDevice::device);
  ASSERT_NE(volume, volumes.end()) << drive->target;
  EXPECT_EQ(volume->drive_type, static_cast<unsigned int>(DRIVE_FIXED));
}

TEST(ModulesTest, AnImageResourceMappingIsNotExecutable) {
  const ProcessHandle self = OpenSelf(ProcessAccess::kQueryLimited);
  const Result<bool> executable =
      QueryImageNotExecutable(self.get(), BaseOf(GetModuleHandleW(nullptr)));
  ASSERT_TRUE(executable) << executable.error().ToString();
  EXPECT_FALSE(*executable);
  // cmd.exe, not loaded here: this executable mapped so read executable (20348, 26100).
  const Result<testing::LoadedModule> resource = testing::LoadedModule::Load(
      (SystemDirectory() / L"cmd.exe").wstring(), testing::LoadAs::kImageResource);
  ASSERT_TRUE(resource) << resource.error().ToString();
  const Result<bool> mapped = QueryImageNotExecutable(self.get(), resource->base());
  ASSERT_TRUE(mapped) << mapped.error().ToString();
  EXPECT_TRUE(*mapped);
}

TEST(ModulesTest, AnUnlinkedModuleIsInTheRegionsOnly) {
  const Result<std::wstring> folder = testing::ExecutableFolder();
  ASSERT_TRUE(folder);
  const std::filesystem::path fixture = std::filesystem::path(*folder) / kFixtureDll;
  if (!std::filesystem::exists(fixture)) {
    GTEST_SKIP() << fixture << " is not built";
  }
  const Result<testing::LoadedModule> module =
      testing::LoadedModule::Load(fixture.wstring(), testing::LoadAs::kModule);
  ASSERT_TRUE(module) << module.error().ToString();
  const std::uint64_t base = module->base();
  {
    Result<testing::UnlinkedModule> unlinked = testing::UnlinkedModule::Unlink(base);
    ASSERT_TRUE(unlinked) << unlinked.error().ToString();
    const LoaderLists lists =
        ReadLoaderLists(OpenSelf(ProcessAccess::kQueryLimitedAndVmRead), DirectCalls());
    ASSERT_TRUE(lists.native) << lists.native.error().ToString();
    EXPECT_EQ(lists.native->end, LoaderListEnd::kComplete);
    EXPECT_FALSE(Lists(*lists.native, base));
    const Result<MappedRegionList> regions =
        ReadMappedRegions(OpenSelf(ProcessAccess::kQueryLimited).get(), std::stop_token());
    ASSERT_TRUE(regions) << regions.error().ToString();
    EXPECT_NE(RegionAt(regions->regions, base), nullptr);
  }
  const LoaderLists relinked =
      ReadLoaderLists(OpenSelf(ProcessAccess::kQueryLimitedAndVmRead), DirectCalls());
  ASSERT_TRUE(relinked.native);
  EXPECT_TRUE(Lists(*relinked.native, base));
}

TEST(ModulesTest, ACycleInAChildsLoaderListIsReported) {
  const test_support::ScopedTempDir directory;
  Result<layouts::Wow64Child> child =
      layouts::Wow64Child::Start(SystemDirectory() / L"cmd.exe", directory.path());
  ASSERT_TRUE(child) << child.error().ToString();
  ASSERT_TRUE(child->WaitUntilRunning());
  ASSERT_TRUE(testing::LinkLastEntryBack(child->process()));
  Result<ProcessHandle> handle =
      ProcessHandle::Open(GetProcessId(child->process()), ProcessAccess::kQueryLimitedAndVmRead);
  ASSERT_TRUE(handle) << handle.error().ToString();
  const LoaderLists lists = ReadLoaderLists(*handle, DirectCalls());
  ASSERT_TRUE(lists.native) << lists.native.error().ToString();
  EXPECT_EQ(lists.native->end, LoaderListEnd::kCycle);
  EXPECT_FALSE(lists.native->modules.empty());
}

TEST(ModulesTest, AWow64ChildHasTwoListsSharingItsExecutable) {
  const std::optional<std::filesystem::path> image = layouts::Wow64CommandProcessor();
  if (!image) {
    GTEST_SKIP() << "WOW64 is not installed";
  }
  const test_support::ScopedTempDir directory;
  Result<layouts::Wow64Child> child = layouts::Wow64Child::Start(*image, directory.path());
  ASSERT_TRUE(child) << child.error().ToString();
  ASSERT_TRUE(child->WaitUntilRunning());
  Result<ProcessHandle> handle =
      ProcessHandle::Open(GetProcessId(child->process()), ProcessAccess::kQueryLimitedAndVmRead);
  ASSERT_TRUE(handle) << handle.error().ToString();
  const LoaderLists lists = ReadLoaderLists(*handle, DirectCalls());
  ASSERT_TRUE(lists.native) << lists.native.error().ToString();
  const Result<LoaderModuleList> wow64 = lists.wow64.value_or(
      std::unexpected(Error::Win32(ERROR_NOT_FOUND, L"the WOW64 process has no WOW64 list")));
  ASSERT_TRUE(wow64) << wow64.error().ToString();
  ASSERT_FALSE(lists.native->modules.empty());
  ASSERT_FALSE(wow64->modules.empty());
  // The executable heads both lists at one base (P4 L7).
  EXPECT_EQ(lists.native->modules.front().base, wow64->modules.front().base);
  EXPECT_TRUE(std::ranges::any_of(lists.native->modules, [](const LoaderModule& module) {
    return EqualsIgnoringCase(module.name, L"wow64.dll");
  }));
  EXPECT_TRUE(std::ranges::any_of(wow64->modules, [](const LoaderModule& module) {
    return EqualsIgnoringCase(module.name, L"kernel32.dll");
  }));
}

TEST(ModulesTest, KernelDriversAreListed) {
  const Result<std::vector<KernelDriver>> drivers = ReadKernelDrivers();
  if (!drivers && drivers.error().code() == kErrorPrivilegeNotHeld) {
    return;  // Every address withheld: a token without administrator rights.
  }
  ASSERT_TRUE(drivers) << drivers.error().ToString();
  EXPECT_FALSE(drivers->empty());
  EXPECT_TRUE(std::ranges::any_of(drivers->begin(), drivers->end(),
                                  [](const KernelDriver& driver) { return driver.base != 0; }));
}

// One region past each limit; the walk without them has more.
TEST(ModulesTest, ARegionWalkKeepsToItsLimits) {
  const ProcessHandle self = ProcessHandle::Current();
  const Result<MappedRegionList> whole = ReadMappedRegions(self.get(), {});
  ASSERT_TRUE(whole) << whole.error().ToString();
  EXPECT_FALSE(whole->cut);
  ASSERT_GT(whole->regions.size(), 2U);
  const Result<MappedRegionList> few =
      ReadMappedRegions(self.get(), {}, {.regions = whole->regions.size() / 2});
  ASSERT_TRUE(few) << few.error().ToString();
  EXPECT_TRUE(few->cut);
  EXPECT_EQ(few->regions.size(), whole->regions.size() / 2);
  const Result<MappedRegionList> unnamed = ReadMappedRegions(self.get(), {}, {.name_bytes = 0});
  ASSERT_TRUE(unnamed) << unnamed.error().ToString();
  EXPECT_TRUE(unnamed->cut);
  EXPECT_TRUE(std::ranges::all_of(
      unnamed->regions, [](const MappedRegion& region) { return region.nt_name.empty(); }));
}

}  // namespace
}  // namespace qi::native
