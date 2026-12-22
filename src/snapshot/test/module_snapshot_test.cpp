// Module snapshots of this process and of protected and system processes: the fixture cases of a
// forced relocation, an image-resource mapping, a module loaded without its references and one
// renamed after it loaded (P4 L2-L5), a PID reused since the process list, and the kernel drivers.
// Protected processes (L8) are in the admin lane.

#include "qi/snapshot/module_snapshot.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "fake_sources.h"
#include "qi/native/testing/module_fixtures.h"
#include "qi/native/text.h"
#include "qi/snapshot/module_snapshotter.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/sources.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::snapshot {
namespace {

using native::testing::LoadAs;
using native::testing::LoadedModule;

[[nodiscard]] ModuleSnapshotter MakeSnapshotter() {
  return ModuleSnapshotter(
      ModuleSources{.processes = std::make_unique<NtProcessList>(),
                    .opener = std::make_unique<NativeProcessOpener>(),
                    .loader = std::make_unique<PebLoaderWalk>(),
                    .image_flags = std::make_unique<NtImageFlags>(),
                    .drivers = std::make_unique<NativeKernelDriverList>(),
                    .headers = std::make_unique<FileHeaderReader>(),
                    .system_views = std::make_unique<UnavailableSystemViews>(L"not read here")});
}

[[nodiscard]] std::shared_ptr<const ModuleSnapshot> Take(const ModuleScope& scope) {
  ModuleSnapshotter snapshotter = MakeSnapshotter();
  Result<std::shared_ptr<const ModuleSnapshot>> snapshot =
      snapshotter.TakeModules(scope, std::stop_token());
  EXPECT_TRUE(snapshot) << snapshot.error().ToString();
  snapshotter.ReleaseHandles();
  return snapshot ? *snapshot : std::make_shared<const ModuleSnapshot>();
}

[[nodiscard]] std::shared_ptr<const ModuleSnapshot> TakeSelf() {
  return Take(ModuleScope{.pid = GetCurrentProcessId(), .process = {}});
}

[[nodiscard]] const ModuleRow* RowAt(const ModuleSnapshot& snapshot, std::uint64_t base) {
  const auto found = std::ranges::find(snapshot.rows, base, &ModuleRow::base);
  return found != snapshot.rows.end() ? &*found : nullptr;
}

// The fixture DLL `name` beside the test executable; nullopt when this architecture lacks it.
[[nodiscard]] std::optional<std::filesystem::path> Fixture(const std::wstring& name) {
  const Result<std::wstring> folder = native::testing::ExecutableFolder();
  if (!folder) {
    return std::nullopt;
  }
  std::filesystem::path path = std::filesystem::path(*folder) / name;
  return std::filesystem::exists(path) ? std::optional(path) : std::nullopt;
}

[[nodiscard]] std::wstring FileName(const std::wstring& path) {
  return std::filesystem::path(path).filename().wstring();
}

// Mapping a module raises the process's virtual size, the change the lower pane's Modules view
// queries again for. A resource mapping of the 64-bit command processor: no loader work beside it.
TEST(ModuleSnapshotTest, MappingAModuleRaisesTheVirtualSize) {
  std::array<wchar_t, MAX_PATH> folder{};
  ASSERT_GT(GetSystemDirectoryW(folder.data(), static_cast<UINT>(folder.size())), 0U);
  const std::wstring path = std::wstring(folder.data()) + L"\\cmd.exe";
  const auto virtual_size = [] {
    ProcessHandleCache handles(std::make_unique<NativeProcessOpener>());
    NtProcessList list;
    const Result<RawProcesses> raw = list.Take(handles);
    if (!raw) {
      return std::uint64_t{0};
    }
    const auto self = std::ranges::find(raw->rows, GetCurrentProcessId(),
                                        [](const ProcessRow& row) { return row.key.pid; });
    return self == raw->rows.end() ? std::uint64_t{0} : self->virtual_size.value_or(0);
  };
  static_cast<void>(virtual_size());  // The heap takes what its buffers need.
  const std::uint64_t before = virtual_size();
  ASSERT_GT(before, 0U);
  const Result<LoadedModule> mapped = LoadedModule::Load(path, LoadAs::kImageResource);
  ASSERT_TRUE(mapped) << mapped.error().ToString();
  EXPECT_GT(virtual_size(), before);
}

// A PID reused between the process list and the open fails that process as exited: no rows of the
// process that took the PID.
TEST(ModuleSnapshotTest, AReusedPidReadsNoOtherProcess) {
  auto system = std::make_shared<FakeSystem>();
  system->create_times[kMockPid] = kSecondCreate;
  ProcessRow listed;
  listed.key = ProcessKey{.pid = kMockPid, .create_time = kFirstCreate};
  listed.name = L"mock.exe";
  ModuleSnapshotter snapshotter(
      ModuleSources{.processes = std::make_unique<ListedProcesses>(std::vector<ProcessRow>{listed}),
                    .opener = std::make_unique<FakeOpener>(system),
                    .loader = std::make_unique<PebLoaderWalk>(),
                    .image_flags = std::make_unique<NtImageFlags>(),
                    .drivers = std::make_unique<NativeKernelDriverList>(),
                    .headers = std::make_unique<FileHeaderReader>(),
                    .system_views = std::make_unique<UnavailableSystemViews>(L"not read here")});
  const Result<std::shared_ptr<const ModuleSnapshot>> snapshot =
      snapshotter.TakeModules(ModuleScope{}, std::stop_token());
  ASSERT_TRUE(snapshot) << snapshot.error().ToString();
  ASSERT_EQ((*snapshot)->processes.size(), 1U);
  EXPECT_FALSE((*snapshot)->processes.front().failure.empty());
  EXPECT_TRUE((*snapshot)->rows.empty());
  snapshotter.ReleaseHandles();
  EXPECT_EQ(system->open_handles, 0U);
}

// Records the stop token each walk is given.
class RecordingWalk final : public LoaderWalk {
 public:
  explicit RecordingWalk(std::shared_ptr<std::vector<std::stop_token>> tokens)
      : tokens_(std::move(tokens)) {}
  [[nodiscard]] native::LoaderLists Read(std::uint32_t /*pid*/,
                                         const std::stop_token& stop) override {
    tokens_->push_back(stop);
    return {};
  }

 private:
  std::shared_ptr<std::vector<std::stop_token>> tokens_;
};

// The loader walk can wait for the WOW64 layout check: it is given the snapshot's own token.
TEST(ModuleSnapshotTest, TheLoaderWalkIsGivenTheStopToken) {
  const auto tokens = std::make_shared<std::vector<std::stop_token>>();
  const std::stop_source stop;
  ModuleSnapshotter snapshotter(
      ModuleSources{.processes = std::make_unique<NtProcessList>(),
                    .opener = std::make_unique<NativeProcessOpener>(),
                    .loader = std::make_unique<RecordingWalk>(tokens),
                    .image_flags = std::make_unique<NtImageFlags>(),
                    .drivers = std::make_unique<NativeKernelDriverList>(),
                    .headers = std::make_unique<FileHeaderReader>(),
                    .system_views = std::make_unique<UnavailableSystemViews>(L"not read here")});
  ASSERT_TRUE(snapshotter.TakeModules(ModuleScope{.pid = GetCurrentProcessId(), .process = {}},
                                      stop.get_token()));
  EXPECT_EQ(*tokens, std::vector<std::stop_token>{stop.get_token()});
}

// A driver list whose addresses are all withheld (native::ReadKernelDrivers' failure): System
// gets one failure marked withheld and no rows.
class WithheldDrivers final : public KernelDriverList {
 public:
  [[nodiscard]] Result<std::vector<native::KernelDriver>> Read() override {
    return std::unexpected(
        Error::Win32(native::kErrorPrivilegeNotHeld, L"every driver address is withheld"));
  }
};

TEST(ModuleSnapshotTest, WithheldDriverAddressesFailTheSystemProcess) {
  ProcessRow system;
  system.key = ProcessKey{.pid = kSystemPid, .create_time = kFirstCreate};
  system.name = L"System";
  ModuleSnapshotter snapshotter(
      ModuleSources{.processes = std::make_unique<ListedProcesses>(std::vector<ProcessRow>{system}),
                    .opener = std::make_unique<FakeOpener>(std::make_shared<FakeSystem>()),
                    .loader = std::make_unique<PebLoaderWalk>(),
                    .image_flags = std::make_unique<NtImageFlags>(),
                    .drivers = std::make_unique<WithheldDrivers>(),
                    .headers = std::make_unique<FileHeaderReader>(),
                    .system_views = std::make_unique<UnavailableSystemViews>(L"not read here")});
  const Result<std::shared_ptr<const ModuleSnapshot>> snapshot =
      snapshotter.TakeModules(ModuleScope{}, std::stop_token());
  ASSERT_TRUE(snapshot) << snapshot.error().ToString();
  ASSERT_EQ((*snapshot)->processes.size(), 1U);
  EXPECT_TRUE((*snapshot)->processes.front().drivers_withheld);
  EXPECT_FALSE((*snapshot)->processes.front().failure.empty());
  EXPECT_TRUE((*snapshot)->rows.empty());
}

TEST(ModuleSnapshotTest, ThisProcessListsItsExecutableFromTheLoader) {
  const std::shared_ptr<const ModuleSnapshot> snapshot = TakeSelf();
  ASSERT_EQ(snapshot->processes.size(), 1U);
  EXPECT_TRUE(snapshot->processes.front().failure.empty()) << snapshot->processes.front().failure;
  EXPECT_FALSE(snapshot->processes.front().protected_process);
  const auto base =
      static_cast<std::uint64_t>(std::bit_cast<std::uintptr_t>(GetModuleHandleW(nullptr)));
  const ModuleRow* exe = RowAt(*snapshot, base);
  ASSERT_NE(exe, nullptr);
  EXPECT_EQ(exe->kind, ModuleKind::kImage);
  EXPECT_EQ(exe->lists, LoaderMembership::kNative);
  EXPECT_EQ(exe->loader_reason, LoaderReason::kNone);
  EXPECT_TRUE(exe->load_count.has_value());
  EXPECT_FALSE(exe->image_resource);
  EXPECT_NE(exe->relocation, Relocation::kUnknown);
  EXPECT_NE(exe->relocation, Relocation::kForced);
#if defined(_M_ARM64)
  EXPECT_EQ(exe->architecture, ModuleArchitecture::kArm64);
#else
  EXPECT_EQ(exe->architecture, ModuleArchitecture::kX64);
#endif
  EXPECT_TRUE(std::ranges::is_sorted(snapshot->rows, {}, &ModuleRow::base));
}

TEST(ModuleSnapshotTest, AFixedBaseDllMovedFromItsBaseIsAForcedRelocation) {
  const std::optional<std::filesystem::path> a = Fixture(L"qi_fixture_base_a.dll");
  const std::optional<std::filesystem::path> b = Fixture(L"qi_fixture_base_b.dll");
  if (!a || !b) {
    GTEST_SKIP() << "the fixed-base fixtures are built for x64 only";
  }
  const Result<LoadedModule> first = LoadedModule::Load(a->wstring(), LoadAs::kModule);
  ASSERT_TRUE(first) << first.error().ToString();
  const Result<LoadedModule> second = LoadedModule::Load(b->wstring(), LoadAs::kModule);
  ASSERT_TRUE(second) << second.error().ToString();
  ASSERT_NE(first->base(), second->base());
  const std::shared_ptr<const ModuleSnapshot> snapshot = TakeSelf();
  const ModuleRow* moved = RowAt(*snapshot, second->base());
  ASSERT_NE(moved, nullptr);
  EXPECT_EQ(moved->relocation, Relocation::kForced);
  EXPECT_NE(moved->preferred_base, moved->base);
  const ModuleRow* placed = RowAt(*snapshot, first->base());
  ASSERT_NE(placed, nullptr);
  // The first may also have been moved, when something else held its range.
  EXPECT_EQ(placed->relocation,
            placed->base == placed->preferred_base ? Relocation::kNone : Relocation::kForced);
}

TEST(ModuleSnapshotTest, ResourceNoReferencesAndRenamedModules) {
  const std::optional<std::filesystem::path> plain = Fixture(L"qi_fixture_plain.dll");
  if (!plain) {
    GTEST_SKIP() << "qi_fixture_plain.dll is not built";
  }
  const test_support::ScopedTempDir directory;
  for (const wchar_t* name : {L"mock_resource.dll", L"mock_noresolve.dll", L"mock_before.dll"}) {
    std::filesystem::copy_file(*plain, directory.path() / name);
  }
  {
    const Result<LoadedModule> resource = LoadedModule::Load(
        (directory.path() / L"mock_resource.dll").wstring(), LoadAs::kImageResource);
    ASSERT_TRUE(resource) << resource.error().ToString();
    const Result<LoadedModule> noresolve = LoadedModule::Load(
        (directory.path() / L"mock_noresolve.dll").wstring(), LoadAs::kNoReferences);
    ASSERT_TRUE(noresolve) << noresolve.error().ToString();
    const Result<LoadedModule> renamed =
        LoadedModule::Load((directory.path() / L"mock_before.dll").wstring(), LoadAs::kModule);
    ASSERT_TRUE(renamed) << renamed.error().ToString();
    std::filesystem::rename(directory.path() / L"mock_before.dll",
                            directory.path() / L"mock_after.dll");
    const std::shared_ptr<const ModuleSnapshot> snapshot = TakeSelf();

    const ModuleRow* mapped = RowAt(*snapshot, resource->base());
    ASSERT_NE(mapped, nullptr);
    EXPECT_TRUE(mapped->image_resource);
    EXPECT_EQ(mapped->lists, LoaderMembership::kNone);
    EXPECT_EQ(FileName(mapped->nt_path), L"mock_resource.dll");

    const ModuleRow* listed = RowAt(*snapshot, noresolve->base());
    ASSERT_NE(listed, nullptr);
    EXPECT_EQ(listed->lists, LoaderMembership::kNative);
    EXPECT_FALSE(listed->image_resource);

    // The loader keeps the name it loaded; the mapping names the file now (P4 L5).
    const ModuleRow* moved = RowAt(*snapshot, renamed->base());
    ASSERT_NE(moved, nullptr);
    EXPECT_EQ(FileName(moved->loader_path), L"mock_before.dll");
    EXPECT_EQ(FileName(moved->nt_path), L"mock_after.dll");
  }
}

TEST(ModuleSnapshotTest, TheSystemProcessListsTheKernelDrivers) {
  const std::shared_ptr<const ModuleSnapshot> snapshot =
      Take(ModuleScope{.pid = kSystemPid, .process = {}});
  ASSERT_EQ(snapshot->processes.size(), 1U);
  EXPECT_TRUE(snapshot->processes.front().protected_process);
  // Without administrator rights every address is withheld (26300): one failure, no rows.
  const ModuleProcess& system = snapshot->processes.front();
  if (system.drivers_withheld) {
    EXPECT_TRUE(snapshot->rows.empty());
    return;
  }
  EXPECT_TRUE(system.failure.empty()) << system.failure;
  EXPECT_FALSE(snapshot->rows.empty());
  EXPECT_TRUE(std::ranges::all_of(
      snapshot->rows, [](const ModuleRow& row) { return row.kind == ModuleKind::kImage; }));
}

TEST(ModuleSnapshotTest, AProcessNamePrefixScopesTheSnapshot) {
  const std::shared_ptr<const ModuleSnapshot> snapshot =
      Take(ModuleScope{.pid = std::nullopt, .process = L"QI_SNAPSHOT_T"});
  ASSERT_FALSE(snapshot->processes.empty());
  for (const ModuleProcess& process : snapshot->processes) {
    EXPECT_TRUE(native::ContainsIgnoringCase(process.name, L"qi_snapshot_t")) << process.name;
  }
}

}  // namespace
}  // namespace qi::snapshot
