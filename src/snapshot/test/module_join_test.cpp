// The join of the region walk with the loader lists, and the fields read from an image's file
// headers, on made-up inputs.

#include "module_join.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/native/modules.h"
#include "qi/pe/pe_image.h"
#include "qi/snapshot/module_snapshot.h"

namespace qi::snapshot::detail {
namespace {

constexpr ProcessKey kProcess{.pid = 5412, .create_time = 1};
constexpr std::uint64_t kExe = 0x7FF600000000;
constexpr std::uint64_t kNtdll = 0x7FFA00000000;
constexpr std::uint64_t kResource = 0x20000000;
constexpr std::uint64_t kView = 0x30000000;
constexpr std::uint64_t kUnnamedView = 0x40000000;
constexpr std::uint64_t kGone = 0x7FF900000000;
constexpr std::uint32_t kImageSize = 0x10000;
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorNotSupported = 50;
constexpr std::uint32_t kErrorFileNotFound = 2;

[[nodiscard]] native::LoaderModule Entry(std::uint64_t base, const std::wstring& path,
                                         std::uint32_t count) {
  return native::LoaderModule{.base = base,
                              .size = kImageSize,
                              .path = path,
                              .name = path.substr(path.rfind(L'\\') + 1),
                              .load_count = count,
                              .load_reason = native::LoadReason::kStaticDependency,
                              .load_time = 1};
}

[[nodiscard]] std::vector<native::MappedRegion> Regions() {
  return {
      {.base = kResource,
       .size = kImageSize,
       .kind = native::RegionKind::kImage,
       .nt_name = L"\\Device\\HarddiskVolume3\\mock\\mock.resources.dll"},
      {.base = kView,
       .size = kImageSize,
       .kind = native::RegionKind::kMapped,
       .nt_name = L"\\Device\\HarddiskVolume3\\mock\\mock_data.bin"},
      {.base = kUnnamedView,
       .size = kImageSize,
       .kind = native::RegionKind::kMapped,
       .nt_name = L""},
      {.base = kExe,
       .size = kImageSize,
       .kind = native::RegionKind::kImage,
       .nt_name = L"\\Device\\HarddiskVolume3\\mock\\mock.exe"},
      {.base = kNtdll,
       .size = kImageSize,
       .kind = native::RegionKind::kImage,
       .nt_name = L"\\Device\\HarddiskVolume3\\Windows\\System32\\ntdll.dll"},
  };
}

[[nodiscard]] const ModuleRow* RowAt(const std::vector<ModuleRow>& rows, std::uint64_t base) {
  for (const ModuleRow& row : rows) {
    if (row.base == base) {
      return &row;
    }
  }
  return nullptr;
}

[[nodiscard]] NotExecutableQuery ResourceAt(std::uint64_t resource) {
  return [resource](std::uint64_t base) -> std::optional<bool> { return base == resource; };
}

TEST(ModuleJoinTest, JoinsTheRegionsWithTheNativeList) {
  native::LoaderLists lists;
  lists.native =
      native::LoaderModuleList{.modules = {Entry(kExe, L"C:\\mock\\mock.exe", 1),
                                           Entry(kNtdll, L"C:\\Windows\\System32\\ntdll.dll", 2)},
                               .end = native::LoaderListEnd::kComplete};
  const std::vector<native::MappedRegion> regions = Regions();
  const std::vector<ModuleRow> rows =
      JoinModules(kProcess, regions, lists, false, ResourceAt(kResource));
  // The unnamed view is left out; the rows are in base order.
  ASSERT_EQ(rows.size(), 4U);
  EXPECT_EQ(rows.front().base, kResource);
  EXPECT_EQ(rows.back().base, kNtdll);
  const ModuleRow* exe = RowAt(rows, kExe);
  ASSERT_NE(exe, nullptr);
  EXPECT_EQ(exe->lists, LoaderMembership::kNative);
  EXPECT_EQ(exe->loader_reason, LoaderReason::kNone);
  EXPECT_EQ(exe->load_count, 1U);
  EXPECT_EQ(exe->loader_path, L"C:\\mock\\mock.exe");
  EXPECT_EQ(exe->nt_path, L"\\Device\\HarddiskVolume3\\mock\\mock.exe");
  const ModuleRow* resource = RowAt(rows, kResource);
  ASSERT_NE(resource, nullptr);
  EXPECT_TRUE(resource->image_resource);
  EXPECT_EQ(resource->lists, LoaderMembership::kNone);
  EXPECT_EQ(resource->loader_reason, LoaderReason::kNotListed);
  EXPECT_FALSE(resource->load_count.has_value());
  const ModuleRow* view = RowAt(rows, kView);
  ASSERT_NE(view, nullptr);
  EXPECT_EQ(view->kind, ModuleKind::kMapped);
  EXPECT_FALSE(view->image_resource);
}

TEST(ModuleJoinTest, AnImageInBothListsOfAWow64ProcessIsOneRow) {
  native::LoaderLists lists;
  lists.native =
      native::LoaderModuleList{.modules = {Entry(kExe, L"C:\\mock\\mock.exe", 1),
                                           Entry(kNtdll, L"C:\\Windows\\System32\\ntdll.dll", 2)},
                               .end = native::LoaderListEnd::kComplete};
  lists.wow64 = native::LoaderModuleList{.modules = {Entry(kExe, L"C:\\mock\\mock.exe", 3),
                                                     Entry(kResource, L"C:\\mock\\mock32.dll", 4)},
                                         .end = native::LoaderListEnd::kComplete};
  const std::vector<native::MappedRegion> regions = Regions();
  const std::vector<ModuleRow> rows =
      JoinModules(kProcess, regions, lists, false, ResourceAt(kResource));
  ASSERT_EQ(rows.size(), 4U);
  const ModuleRow* exe = RowAt(rows, kExe);
  ASSERT_NE(exe, nullptr);
  EXPECT_EQ(exe->lists, LoaderMembership::kBoth);
  EXPECT_EQ(exe->load_count, 1U);  // From the native entry.
  const ModuleRow* wow64 = RowAt(rows, kResource);
  ASSERT_NE(wow64, nullptr);
  EXPECT_EQ(wow64->lists, LoaderMembership::kWow64);
  EXPECT_FALSE(wow64->image_resource);  // Listed: never asked.
  EXPECT_EQ(RowAt(rows, kNtdll)->lists, LoaderMembership::kNative);
}

TEST(ModuleJoinTest, ALoaderEntryNoRegionHoldsIsStillARow) {
  native::LoaderLists lists;
  lists.native = native::LoaderModuleList{
      .modules = {Entry(kExe, L"C:\\mock\\mock.exe", 1), Entry(kGone, L"C:\\mock\\gone.dll", 1)},
      .end = native::LoaderListEnd::kComplete};
  const std::vector<native::MappedRegion> regions = Regions();
  const std::vector<ModuleRow> rows = JoinModules(kProcess, regions, lists, false, nullptr);
  const ModuleRow* gone = RowAt(rows, kGone);
  ASSERT_NE(gone, nullptr);
  EXPECT_EQ(gone->kind, ModuleKind::kImage);
  EXPECT_EQ(gone->lists, LoaderMembership::kNative);
  EXPECT_TRUE(gone->nt_path.empty());
  EXPECT_EQ(gone->size, kImageSize);
}

TEST(ModuleJoinTest, AProtectedProcessKeepsItsRegionsWithTheReason) {
  native::LoaderLists lists;
  lists.native = std::unexpected(Error::Win32(kErrorAccessDenied, L"OpenProcess"));
  const std::vector<native::MappedRegion> regions = Regions();
  const std::vector<ModuleRow> rows =
      JoinModules(kProcess, regions, lists, true, ResourceAt(kResource));
  ASSERT_EQ(rows.size(), 4U);
  EXPECT_EQ(RowAt(rows, kExe)->loader_reason, LoaderReason::kProtected);
  EXPECT_TRUE(RowAt(rows, kResource)->image_resource);
  // A mapped view has no loader fields to explain.
  EXPECT_EQ(RowAt(rows, kView)->loader_reason, LoaderReason::kNotListed);
}

TEST(ModuleJoinTest, TheAbsentReasonFollowsTheLists) {
  native::LoaderLists lists;
  lists.native = std::unexpected(Error::Win32(kErrorAccessDenied, L"OpenProcess"));
  EXPECT_EQ(ReasonForAbsent(lists, false).reason, LoaderReason::kAccessDenied);
  EXPECT_EQ(ReasonForAbsent(lists, true).reason, LoaderReason::kProtected);
  // The protection level unknown: access denied names no cause.
  EXPECT_EQ(ReasonForAbsent(lists, std::nullopt).reason, LoaderReason::kFailed);
  lists.native = std::unexpected(Error::Win32(kErrorNotSupported, L"loader walk"));
  EXPECT_EQ(ReasonForAbsent(lists, false).reason, LoaderReason::kUnavailable);
  lists.native = std::unexpected(Error::Win32(kErrorFileNotFound, L"mock"));
  const AbsentReason failed = ReasonForAbsent(lists, false);
  EXPECT_EQ(failed.reason, LoaderReason::kFailed);
  EXPECT_EQ(failed.detail, Error::Win32(kErrorFileNotFound, L"mock").ToString());
  lists.native = native::LoaderModuleList{.modules = {}, .end = native::LoaderListEnd::kCycle};
  EXPECT_EQ(ReasonForAbsent(lists, false).reason, LoaderReason::kIncomplete);
  lists.native = native::LoaderModuleList{.modules = {}, .end = native::LoaderListEnd::kComplete};
  EXPECT_EQ(ReasonForAbsent(lists, false).reason, LoaderReason::kNotListed);
  lists.wow64 = native::LoaderModuleList{.modules = {}, .end = native::LoaderListEnd::kChanged};
  EXPECT_EQ(ReasonForAbsent(lists, false).reason, LoaderReason::kIncomplete);
}

TEST(ModuleJoinTest, TheHeadersGiveRelocationAndArchitecture) {
  constexpr std::uint64_t kPreferred = 0x10000000;
  constexpr std::uint16_t kMachineX64 = 0x8664;
  constexpr std::uint16_t kMachineX86 = 0x014C;
  pe::ImageHeaders headers;
  headers.machine = kMachineX64;
  headers.image_base = kPreferred;
  headers.size_of_image = kImageSize;
  ModuleRow row{.process = kProcess, .base = kPreferred, .kind = ModuleKind::kImage};
  ApplyImageHeaders(row, headers, false);
  EXPECT_EQ(row.relocation, Relocation::kNone);
  EXPECT_EQ(row.architecture, ModuleArchitecture::kX64);
  EXPECT_EQ(row.preferred_base, kPreferred);
  row.base = kResource;
  ApplyImageHeaders(row, headers, false);
  EXPECT_EQ(row.relocation, Relocation::kForced);
  headers.dll_characteristics = pe::kDllCharacteristicsDynamicBase;
  ApplyImageHeaders(row, headers, false);
  EXPECT_EQ(row.relocation, Relocation::kAslr);
  // A kernel driver takes its size from the file; a withheld base leaves the relocation unknown.
  ModuleRow driver{.process = kProcess, .base = 0, .kind = ModuleKind::kImage};
  headers.machine = kMachineX86;
  ApplyImageHeaders(driver, headers, true);
  EXPECT_EQ(driver.size, kImageSize);
  EXPECT_EQ(driver.relocation, Relocation::kUnknown);
  EXPECT_EQ(driver.architecture, ModuleArchitecture::kX86);
  // No headers: a WOW64-listed image is x86, anything else unknown.
  ModuleRow unread{.process = kProcess, .base = kExe, .lists = LoaderMembership::kWow64};
  ApplyImageHeaders(unread, std::nullopt, false);
  EXPECT_EQ(unread.architecture, ModuleArchitecture::kX86);
  EXPECT_EQ(unread.relocation, Relocation::kUnknown);
}

TEST(ModuleJoinTest, HeadersAreReadFromTheNtPathFirst) {
  ModuleRow row{.process = kProcess,
                .base = kExe,
                .kind = ModuleKind::kImage,
                .nt_path = L"\\Device\\HarddiskVolume3\\mock\\mock.exe",
                .loader_path = L"C:\\mock\\mock.exe"};
  EXPECT_EQ(HeaderPath(row), L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolume3\\mock\\mock.exe");
  row.nt_path.clear();
  EXPECT_EQ(HeaderPath(row), L"C:\\mock\\mock.exe");
  row.kind = ModuleKind::kMapped;
  EXPECT_EQ(HeaderPath(row), L"");
}

TEST(ModuleJoinTest, DriversAreImageRowsByBase) {
  const std::vector<native::KernelDriver> drivers = {
      {.base = kNtdll, .path = L"\\SystemRoot\\system32\\drivers\\mock.sys"},
      {.base = kExe, .path = L"\\SystemRoot\\system32\\ntoskrnl.exe"}};
  const std::vector<ModuleRow> rows = DriverRows(kProcess, drivers);
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.front().base, kExe);
  EXPECT_EQ(rows.front().nt_path, L"\\SystemRoot\\system32\\ntoskrnl.exe");
  EXPECT_EQ(rows.front().kind, ModuleKind::kImage);
}

}  // namespace
}  // namespace qi::snapshot::detail
