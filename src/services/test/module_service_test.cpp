// The ModuleService on Workers with a ManualDispatcher and this system's sources: one completion
// with this process's modules, the busy count back to 0, a refused pattern; ModuleFilter's rules.

#include "qi/services/module_service.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "module_filter.h"
#include "qi/common/expected.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_source.h"
#include "qi/native/probes.h"
#include "qi/native/testing/module_fixtures.h"
#include "qi/native/text.h"
#include "qi/query/regex.h"
#include "qi/services/busy.h"
#include "qi/services/checked_file.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/process_reads.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using std::chrono::milliseconds;
using test_support::ManualDispatcher;
using test_support::RecordingLogSink;

constexpr milliseconds kBound{60000};
constexpr milliseconds kPoll{100};
constexpr milliseconds kSeveralPeriods{200};  // Of the 1 ms timer.
constexpr std::uint64_t kGeneration = 9;
constexpr std::uint32_t kEndMilliseconds = 5000;  // For the child to end.
constexpr std::uint32_t kErrorTimeout = 1460;     // ERROR_TIMEOUT

// Workers, the dispatcher and the service, shut down before the service is destroyed.
class ModuleServiceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    report_ = native::RunProbes();
    service_ = MakeModuleService({.workers = &workers_,
                                  .dispatcher = &dispatcher_,
                                  .log = &log_,
                                  .report = &report_,
                                  .enricher = &enricher_,
                                  .reads = std::make_shared<workers::DirectProcessReads>()});
  }
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  // Searches with `query` and drains until the completion.
  [[nodiscard]] Result<ModuleSearchResult> Search(
      const ModuleQuery& query, const std::optional<ModuleOrder>& order = std::nullopt) {
    auto result = std::make_shared<Result<ModuleSearchResult>>(
        std::unexpected(Error::Win32(kErrorTimeout, L"no completion")));
    auto completed = std::make_shared<bool>(false);
    const Ticket ticket = service_->Search(
        query, order, kGeneration, ActivityCounts::Enter(counts_, 0, Busy::kBusy),
        [this](std::uint64_t generation, const ModuleCheckProgress& progress) {
          EXPECT_EQ(generation, kGeneration);
          progress_ = progress;
        },
        [result, completed](std::uint64_t generation, Result<ModuleSearchResult> done) {
          EXPECT_EQ(generation, kGeneration);
          *result = std::move(done);
          *completed = true;
        });
    DrainUntil([completed] { return *completed; });
    return *result;
  }

  // SortModules through the service.
  [[nodiscard]] std::vector<std::uint32_t> Sorted(
      std::shared_ptr<const std::vector<FoundModule>> rows, const ModuleOrder& order) {
    const auto sorted = std::make_shared<std::optional<std::vector<std::uint32_t>>>();
    const Ticket ticket = service_->Sort(
        std::move(rows), order, kGeneration, ActivityCounts::Enter(counts_, 0, Busy::kBusy),
        [sorted](std::uint64_t, const Result<std::vector<std::uint32_t>>& done) {
          *sorted = done.value_or(std::vector<std::uint32_t>());
        });
    DrainUntil([sorted] { return sorted->has_value(); });
    return sorted->value_or(std::vector<std::uint32_t>());
  }
  void DrainFor(milliseconds duration) {
    const auto until = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < until) {
      if (dispatcher_.WaitForPost(milliseconds(1))) {
        static_cast<void>(dispatcher_.Drain());
      }
    }
  }
  // Drains until `done` holds or kBound passes.
  void DrainUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      if (dispatcher_.WaitForPost(kPoll)) {
        static_cast<void>(dispatcher_.Drain());
      }
    }
  }

  [[nodiscard]] std::size_t busy() const { return counts_->busy(); }
  [[nodiscard]] ModuleService& service() { return *service_; }
  [[nodiscard]] const ModuleCheckProgress& progress() const noexcept { return progress_; }

 private:
  RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  enrich::Enricher enricher_{workers_, std::make_shared<enrich::SystemFiles>(
                                           std::make_shared<workers::DirectProcessReads>())};
  ModuleCheckProgress progress_;  // The last one reported.
  ManualDispatcher dispatcher_;
  native::ProbeReport report_;
  std::unique_ptr<ModuleService> service_;
  std::shared_ptr<ActivityCounts> counts_ = std::make_shared<ActivityCounts>(1);
};

TEST_F(ModuleServiceTest, ListsThisProcessesNtdllByItsPath) {
  const Result<ModuleSearchResult> result = Search(ModuleQuery{.pattern = L"\\NTDLL.DLL",
                                                               .regex = false,
                                                               .pid = GetCurrentProcessId(),
                                                               .process = L"QI_SERVICES"});
  ASSERT_TRUE(result) << result.error().ToString();
  EXPECT_EQ(busy(), 0U);
  EXPECT_EQ(result->processes, 1U);
  EXPECT_TRUE(result->failures.empty());
  ASSERT_EQ(result->rows->size(), 1U);
  const FoundModule& ntdll = result->rows->front();
  EXPECT_EQ(ntdll.row.process.pid, GetCurrentProcessId());
  EXPECT_TRUE(native::EqualsIgnoringCase(ntdll.process_name.substr(0, 11), L"qi_services"));
  EXPECT_EQ(ntdll.row.kind, snapshot::ModuleKind::kImage);
  EXPECT_EQ(ntdll.row.lists, snapshot::LoaderMembership::kNative);
  EXPECT_EQ(ntdll.path.substr(1, 2), L":\\");
  EXPECT_TRUE(native::EqualsIgnoringCase(ntdll.file, ntdll.path)) << "a 64-bit process";
  EXPECT_EQ(result->modules, 1U);
  EXPECT_TRUE(result->order.empty());
}

// A 32-bit process maps two ntdll.dll, and its loader names both under System32: each row shows the
// file that is mapped.
TEST_F(ModuleServiceTest, AWow64ProcessShowsEachNtdllsOwnFile) {
  std::wstring windows(MAX_PATH, L'\0');
  windows.resize(GetWindowsDirectoryW(windows.data(), MAX_PATH));
  const std::wstring image = windows + L"\\SysWOW64\\cmd.exe";
  if (GetFileAttributesW(image.c_str()) == INVALID_FILE_ATTRIBUTES) {
    GTEST_SKIP() << "WOW64 is not installed";
  }
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  wil::unique_process_information child;
  std::wstring command = L"cmd.exe /d /k";  // Waits at its prompt, in a console without a window.
  ASSERT_NE(CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                           nullptr, windows.c_str(), &startup, &child),
            FALSE)
      << GetLastError();
  const auto end = wil::scope_exit([&child]() noexcept {
    static_cast<void>(TerminateProcess(child.hProcess, 0));
    static_cast<void>(WaitForSingleObject(child.hProcess, kEndMilliseconds));
  });
  // Its lists fill while it starts.
  const FoundModule* x86 = nullptr;
  const FoundModule* x64 = nullptr;
  Result<ModuleSearchResult> result = std::unexpected(Error::Win32(kErrorTimeout, L"not searched"));
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while ((x86 == nullptr || x64 == nullptr) && std::chrono::steady_clock::now() < deadline) {
    result = Search(ModuleQuery{
        .pattern = L"\\ntdll.dll", .regex = false, .pid = child.dwProcessId, .process = {}});
    ASSERT_TRUE(result) << result.error().ToString();
    x86 = nullptr;
    x64 = nullptr;
    for (const FoundModule& module : *result->rows) {
      if (module.row.lists == snapshot::LoaderMembership::kWow64) {
        x86 = &module;
      } else if (module.row.lists == snapshot::LoaderMembership::kNative) {
        x64 = &module;
      }
    }
  }
  ASSERT_NE(x86, nullptr);
  ASSERT_NE(x64, nullptr);
  EXPECT_TRUE(native::EqualsIgnoringCase(x64->path, windows + L"\\System32\\ntdll.dll"))
      << x64->path;
  EXPECT_EQ(x86->path, x86->file);
#if defined(_M_X64)  // ARM64 can map its own build of the 32-bit system files.
  EXPECT_TRUE(native::EqualsIgnoringCase(x86->path, windows + L"\\SysWOW64\\ntdll.dll"))
      << x86->path;
#endif
}

// Cache only, so no server is asked.
TEST_F(ModuleServiceTest, ASearchWithACheckReportsItsProgress) {
  ModuleQuery query{.pattern = {}, .pid = GetCurrentProcessId(), .process = {}};
  query.check = ModuleCheck{.revocation = native::RevocationMode::kCacheOnly};
  const Result<ModuleSearchResult> result = Search(query);
  ASSERT_TRUE(result) << result.error().ToString();
  EXPECT_GT(progress().files, 0U);
  EXPECT_LT(progress().checked, progress().files) << "reported while it ran";
  for (const FoundModule& module : *result->rows) {
    EXPECT_EQ(module.facts == nullptr, FileOf(module).empty()) << module.path;
    EXPECT_EQ(module.mapped_file, L"")
        << module.path << ": every loaded module states its own file";
  }
}

// A loaded DLL is renamed and another file takes its name: the loader list still states the old
// path, so the row names the file that is mapped.
TEST_F(ModuleServiceTest, ARowNamesTheMappedFileWhenThePathIsAnotherOne) {
  const test_support::ScopedTempDir folder;
  const std::filesystem::path stated = folder.path() / L"mockstated.dll";
  const std::filesystem::path moved = folder.path() / L"mockmoved.dll";
  std::wstring system(MAX_PATH, L'\0');
  system.resize(GetSystemDirectoryW(system.data(), MAX_PATH));
  std::filesystem::copy_file(std::filesystem::path(system) / L"version.dll", stated);
  {
    const Result<native::testing::LoadedModule> module =
        native::testing::LoadedModule::Load(stated.wstring(), native::testing::LoadAs::kModule);
    ASSERT_TRUE(module) << module.error().ToString();
    std::filesystem::rename(stated, moved);
    std::filesystem::copy_file(moved, stated);
    const Result<ModuleSearchResult> result =
        Search(ModuleQuery{.pattern = L"mockstated", .pid = GetCurrentProcessId(), .process = {}});
    ASSERT_TRUE(result) << result.error().ToString();
    ASSERT_EQ(result->rows->size(), 1U);
    const FoundModule& row = result->rows->front();
    EXPECT_TRUE(native::EqualsIgnoringCase(row.path, stated.wstring())) << row.path;
    EXPECT_TRUE(native::EqualsIgnoringCase(row.mapped_file, moved.wstring())) << row.mapped_file;
  }
}

// The order asked for comes with the rows, and Sort gives the same one.
TEST_F(ModuleServiceTest, ASearchArrivesSorted) {
  const ModuleOrder by_size{.column = ModuleColumn::kSize, .descending = true, .nt_paths = false};
  const Result<ModuleSearchResult> result =
      Search(ModuleQuery{.pattern = {}, .pid = GetCurrentProcessId(), .process = {}}, by_size);
  ASSERT_TRUE(result) << result.error().ToString();
  ASSERT_EQ(result->order.size(), result->rows->size());
  std::vector<std::uint64_t> sizes;
  std::ranges::transform(result->order, std::back_inserter(sizes),
                         [&result](std::uint32_t row) { return result->rows->at(row).row.size; });
  EXPECT_TRUE(std::ranges::is_sorted(sizes, std::ranges::greater{}));
  EXPECT_EQ(Sorted(result->rows, by_size), result->order);
  EXPECT_EQ(result->by_base, IndexByBase(*result->rows));
}

// The Auto-refresh timer ticks on the controller thread until its ticket cancels it.
TEST_F(ModuleServiceTest, RunEveryTicksUntilCanceled) {
  const auto ticks = std::make_shared<int>(0);
  Ticket timer =
      service().RunEvery(milliseconds(1), kGeneration, [ticks](std::uint64_t generation) {
        EXPECT_EQ(generation, kGeneration);
        ++*ticks;
      });
  DrainUntil([ticks] { return *ticks >= 2; });
  EXPECT_GE(*ticks, 2);
  timer.Cancel();
  // A period already due can post once more; then none.
  DrainFor(kSeveralPeriods);
  const int canceled = *ticks;
  DrainFor(kSeveralPeriods);
  EXPECT_EQ(*ticks, canceled);
}

TEST_F(ModuleServiceTest, ARefusedPatternFailsTheSearch) {
  EXPECT_TRUE(service().CheckPattern(L"a(", true).has_value());
  EXPECT_FALSE(service().CheckPattern(L"a(", false).has_value());
  const Result<ModuleSearchResult> result = Search(
      ModuleQuery{.pattern = L"a(", .regex = true, .pid = GetCurrentProcessId(), .process = {}});
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code(), kErrorInvalidParameter);
  EXPECT_EQ(busy(), 0U);
}

[[nodiscard]] FoundModule Module(const std::wstring& path, const std::wstring& nt_path) {
  FoundModule module;
  module.row.nt_path = nt_path;
  module.path = path;
  return module;
}

TEST(ModuleFilterTest, MatchesThePathOrTheNtPath) {
  const auto fold = std::make_shared<const query::CaseTable>(native::UpperCaseTable());
  const FoundModule module =
      Module(L"C:\\mock\\Mock.dll", L"\\Device\\HarddiskVolume3\\mock\\Mock.dll");
  const auto shows = [&fold, &module](const ModuleQuery& query) {
    return detail::ModuleFilter::Make(query, fold).value().Shows(module, std::stop_token());
  };
  EXPECT_TRUE(shows(ModuleQuery{}));
  EXPECT_TRUE(shows(ModuleQuery{.pattern = L"mock.DLL", .regex = false, .pid = {}, .process = {}}));
  EXPECT_TRUE(shows(ModuleQuery{.pattern = L"harddisk", .regex = false, .pid = {}, .process = {}}));
  EXPECT_FALSE(shows(ModuleQuery{.pattern = L"other", .regex = false, .pid = {}, .process = {}}));
  EXPECT_TRUE(shows(ModuleQuery{.pattern = L"^c:\\\\", .regex = true, .pid = {}, .process = {}}));
  EXPECT_TRUE(
      shows(ModuleQuery{.pattern = L"^\\\\device", .regex = true, .pid = {}, .process = {}}));
  EXPECT_FALSE(shows(ModuleQuery{.pattern = L"^mock", .regex = true, .pid = {}, .process = {}}));
  EXPECT_FALSE(detail::ModuleFilter::Make(
                   ModuleQuery{.pattern = L"a(", .regex = true, .pid = {}, .process = {}}, fold)
                   .has_value());
}

// Mapped views off leaves only executable images; Relocated only leaves the forced relocations.
TEST(ModuleFilterTest, TheKindAndRelocationFilters) {
  const auto fold = std::make_shared<const query::CaseTable>(native::UpperCaseTable());
  const auto shows = [&fold](const FoundModule& module, const ModuleQuery& query) {
    return detail::ModuleFilter::Make(query, fold).value().Shows(module, std::stop_token());
  };
  const ModuleQuery images{.pattern = {}, .pid = {}, .process = {}, .mapped_views = false};
  const ModuleQuery relocated{.pattern = {}, .pid = {}, .process = {}, .relocated_only = true};
  const FoundModule image = Module(L"C:\\mock\\a.dll", L"");
  EXPECT_TRUE(shows(image, images)) << "also one in no loader list";
  EXPECT_FALSE(shows(image, relocated));
  FoundModule view = image;
  view.row.kind = snapshot::ModuleKind::kMapped;
  EXPECT_TRUE(shows(view, ModuleQuery{}));
  EXPECT_FALSE(shows(view, images));
  FoundModule resource = image;
  resource.row.image_resource = true;
  EXPECT_FALSE(shows(resource, images));
  FoundModule moved = image;
  moved.row.relocation = snapshot::Relocation::kAslr;
  EXPECT_FALSE(shows(moved, relocated)) << "ASLR moves nearly every image";
  moved.row.relocation = snapshot::Relocation::kForced;
  EXPECT_TRUE(shows(moved, relocated));
  EXPECT_FALSE(shows(
      moved, ModuleQuery{.pattern = L"b.dll", .pid = {}, .process = {}, .relocated_only = true}))
      << "with the pattern";
}

// A failed process has nothing to match, so its row shows only without a filter on the rows.
TEST(ModuleFilterTest, FailedProcessesShowWithoutAFilter) {
  const auto shows = [](const ModuleQuery& query) {
    return detail::ModuleFilter::Make(query, nullptr).value().ShowsFailures();
  };
  ModuleQuery query{.pattern = {}, .pid = {}, .process = {}, .failed_processes = true};
  EXPECT_TRUE(shows(query));
  query.mapped_views = false;
  EXPECT_TRUE(shows(query));
  query.relocated_only = true;
  EXPECT_FALSE(shows(query));
  query.relocated_only = false;
  query.pattern = L"mock";
  EXPECT_FALSE(shows(query));
  EXPECT_FALSE(shows(ModuleQuery{})) << "not asked for, as qi modules";
}

// An image in the WOW64 list, alone or in both, shows the file that is mapped; the others show the
// loader path.
TEST(ShownPathTest, AWow64ImageShowsTheMappedFile) {
  const std::wstring mapped = L"C:\\Windows\\SysWOW64\\mock.dll";
  const std::wstring loader = L"C:\\Windows\\System32\\mock.dll";
  snapshot::ModuleRow row;
  row.loader_path = loader;
  using enum snapshot::LoaderMembership;
  for (const snapshot::LoaderMembership lists : {kWow64, kBoth}) {
    row.lists = lists;
    EXPECT_EQ(detail::ShownPath(row, mapped), mapped);
    EXPECT_EQ(detail::ShownPath(row, {}), loader) << "no mapped path";
    EXPECT_EQ(detail::ShownPath(row, L"\\Device\\MockVolume\\mock.dll"), loader) << "no drive";
  }
  row.lists = kNative;
  EXPECT_EQ(detail::ShownPath(row, mapped), loader);
  row.lists = kNone;
  row.loader_path.clear();
  EXPECT_EQ(detail::ShownPath(row, mapped), mapped);
}

TEST(ShellPathTest, OnlyADriveOrUncPathIsAFileForTheShell) {
  EXPECT_EQ(detail::ShellPath(L"C:\\mock\\a.dll"), L"C:\\mock\\a.dll");
  EXPECT_EQ(detail::ShellPath(L"\\\\?\\C:\\mock\\a.dll"), L"C:\\mock\\a.dll");
  EXPECT_EQ(detail::ShellPath(L"\\\\mock\\share\\a.dll"), L"\\\\mock\\share\\a.dll");
  EXPECT_EQ(detail::ShellPath(L"\\\\?\\UNC\\mock\\share\\a.dll"), L"\\\\mock\\share\\a.dll");
  for (const wchar_t* other :
       {L"", L"C:", L"C:\\", L"a.dll", L"\\Device\\HarddiskVolume3\\a.dll",
        L"\\\\?\\Volume{mock}\\a.dll", L"\\\\.\\pipe\\mock", L"C:mock.dll", L"\\SystemRoot\\a.sys",
        L"\\\\?\\C:\\mock\\a.dll.", L"C:\\mock \\a.dll", L"\\\\;Z:0\\mock\\share\\a.dll",
        L"\\\\?\\UNC\\;Z:0\\mock\\share\\a.dll"}) {
    EXPECT_EQ(detail::ShellPath(other), L"") << std::wstring(other);
  }
}

// Each column orders by its value, a missing one first, and descending reverses it but for equal
// rows, which keep their order.
TEST(SortModulesTest, EachColumnOrdersByItsValue) {
  std::vector<FoundModule> rows{Module(L"C:\\b.dll", L"\\Device\\a.dll"),
                                Module(L"C:\\A.dll", L"\\Device\\b.dll")};
  FoundModule& first = rows.at(0);
  FoundModule& second = rows.at(1);
  first.process_name = L"mockb.exe";
  second.process_name = L"MOCKA.exe";
  first.row.process.pid = 2;
  second.row.process.pid = 1;
  first.row.base = 2;
  second.row.base = 1;
  first.row.size = 2;
  second.row.size = 1;
  first.row.image_resource = true;
  first.row.architecture = snapshot::ModuleArchitecture::kX64;
  second.row.architecture = snapshot::ModuleArchitecture::kX86;
  first.row.relocation = snapshot::Relocation::kForced;
  second.row.relocation = snapshot::Relocation::kNone;
  first.row.load_count = 1;
  first.row.load_reason = native::LoadReason::kDynamicLoad;
  const std::vector<std::uint32_t> swapped{1, 0};
  const std::vector<std::uint32_t> kept{0, 1};
  for (const ModuleColumn column :
       {ModuleColumn::kProcess, ModuleColumn::kPid, ModuleColumn::kBase, ModuleColumn::kSize,
        ModuleColumn::kKind, ModuleColumn::kPath, ModuleColumn::kArchitecture,
        ModuleColumn::kRelocation, ModuleColumn::kLoadCount, ModuleColumn::kLoadReason}) {
    EXPECT_EQ(SortModules(rows, {.column = column, .descending = false, .nt_paths = false}),
              swapped)
        << static_cast<int>(column);
    EXPECT_EQ(SortModules(rows, {.column = column, .descending = true, .nt_paths = false}), kept)
        << static_cast<int>(column);
  }
  EXPECT_EQ(
      SortModules(rows, {.column = ModuleColumn::kPath, .descending = false, .nt_paths = true}),
      kept);
  second = first;
  EXPECT_EQ(
      SortModules(rows, {.column = ModuleColumn::kPid, .descending = true, .nt_paths = false}),
      kept)
      << "stable";
}

// The rows whose file is trusted come last, by signer; an image not fully compared is before them.
TEST(SortModulesTest, AnImageNotFullyComparedIsNotAmongTheTrustedOnes) {
  const auto checked = [](enrich::Verdict verdict, const wchar_t* signer) {
    FoundModule module = Module(L"C:\\mock.exe", L"\\Device\\mock.exe");
    module.facts = std::make_shared<const enrich::FileFacts>(
        enrich::FileFacts{.signature = enrich::Signature{.verdict = verdict, .signer = signer}});
    return module;
  };
  const std::vector<FoundModule> rows{checked(enrich::Verdict::kVerified, L"Mock A"),
                                      checked(enrich::Verdict::kPartlyCompared, L"Mock B"),
                                      checked(enrich::Verdict::kUnsigned, L"")};
  EXPECT_EQ(SortModules(
                rows, {.column = ModuleColumn::kVerified, .descending = false, .nt_paths = false}),
            (std::vector<std::uint32_t>{2, 1, 0}));
}

// The index orders by process, then base, and finds every row at a base in row order.
TEST(IndexByBaseTest, FindsTheRowsAtABase) {
  std::vector<FoundModule> rows(4);
  const ProcessKey later{.pid = 1, .create_time = 2};
  const ProcessKey earlier{.pid = 1, .create_time = 1};
  rows.at(0).row.process = later;
  rows.at(0).row.base = 1;
  rows.at(1).row.process = earlier;
  rows.at(1).row.base = 2;
  rows.at(2).row.process = later;
  rows.at(2).row.base = 1;
  rows.at(3).row.process = earlier;
  rows.at(3).row.base = 1;
  const std::vector<std::uint32_t> by_base = IndexByBase(rows);
  EXPECT_EQ(by_base, (std::vector<std::uint32_t>{3, 1, 0, 2}));
  const std::span<const std::uint32_t> at = RowsAt(rows, by_base, later, 1);
  EXPECT_EQ(std::vector(at.begin(), at.end()), (std::vector<std::uint32_t>{0, 2}));
  EXPECT_TRUE(RowsAt(rows, by_base, later, 2).empty());
  EXPECT_TRUE(RowsAt({}, {}, later, 1).empty());
}

// One filter matches many rows with one compiled pattern and one workspace.
TEST(ModuleFilterTest, OneFilterServesManyRows) {
  const auto fold = std::make_shared<const query::CaseTable>(native::UpperCaseTable());
  const auto filter = detail::ModuleFilter::Make(
      ModuleQuery{.pattern = L"\\.dll$", .regex = true, .pid = {}, .process = {}}, fold);
  ASSERT_TRUE(filter.has_value());
  constexpr int kRows = 100;
  for (int i = 0; i < kRows; ++i) {
    EXPECT_TRUE(filter->Shows(Module(L"C:\\mock\\a.dll", L""), std::stop_token()));
    EXPECT_FALSE(filter->Shows(Module(L"C:\\mock\\a.exe", L""), std::stop_token()));
  }
}

}  // namespace
}  // namespace qi::services
