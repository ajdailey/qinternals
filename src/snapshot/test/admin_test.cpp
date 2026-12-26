// Elevated: every process Toolhelp32 lists is in the process list taken at the same time, with
// the same parent PID and, where this token can open it, the same create time; the System
// process's kernel drivers carry bases and their files' sizes, and its named user-mode views come
// from the map-file rundown.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/etw/map_file_rundown.h"
#include "qi/native/devices.h"
#include "qi/native/processes.h"
#include "qi/native/scoped_privilege.h"
#include "qi/native/text.h"
#include "qi/pe/pe_image.h"
#include "qi/snapshot/module_snapshotter.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/process_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/rundown_report.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/process_reads.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::snapshot {
namespace {

using test_support::ValueOf;

[[nodiscard]] std::map<std::uint32_t, native::ToolhelpProcess> ByPid(
    std::vector<native::ToolhelpProcess> processes) {
  std::map<std::uint32_t, native::ToolhelpProcess> by_pid;
  for (native::ToolhelpProcess& process : processes) {
    by_pid.emplace(process.pid, std::move(process));
  }
  return by_pid;
}

// A process can start or exit between the reads, so the check covers the processes both
// Toolhelp32 reads list, one before and one after the process list, with the same parent: those
// were running throughout (a PID reused between the reads with the same parent PID is not told
// apart).
TEST(SnapshotAdminTest, EveryToolhelpProcessIsInTheProcessList) {
  Result<native::ScopedPrivilege> debug =
      native::ScopedPrivilege::Enable(native::Privilege::kDebug);
  ASSERT_TRUE(debug) << debug.error().ToString();
  const Result<std::vector<native::ToolhelpProcess>> before = native::ToolhelpProcesses();
  ProcessSnapshotter snapshotter(
      std::make_unique<NtProcessList>(), std::make_unique<NtProcessorSource>(),
      std::make_unique<NativeProcessOpener>(), NativeAccountLookup(),
      std::make_unique<UnavailableGuiResources>(), std::make_unique<NativeServiceList>());
  const Result<std::shared_ptr<const ProcessSnapshot>> snapshot =
      snapshotter.Take(ColumnSet(), std::stop_token());
  const Result<std::vector<native::ToolhelpProcess>> after = native::ToolhelpProcesses();
  ASSERT_TRUE(before && snapshot && after);

  const std::map<std::uint32_t, native::ToolhelpProcess> later = ByPid(*after);
  std::size_t compared = 0;
  std::size_t create_times = 0;
  for (const native::ToolhelpProcess& process : *before) {
    const auto again = later.find(process.pid);
    if (again == later.end() || again->second.parent_pid != process.parent_pid) {
      continue;
    }
    const auto row = std::ranges::find_if((*snapshot)->rows, [&process](const ProcessRow& r) {
      return r.key.pid == process.pid && r.kind != RowKind::kInterrupts;
    });
    ASSERT_NE(row, (*snapshot)->rows.end()) << "PID " << process.pid << " missing";
    EXPECT_EQ(row->parent_pid, process.parent_pid) << "PID " << process.pid;
    ++compared;
    if (process.pid == kIdlePid) {
      continue;
    }
    const Result<native::ProcessHandle> handle =
        native::ProcessHandle::Open(process.pid, native::ProcessAccess::kQueryLimited);
    if (!handle) {
      continue;  // Protected or minimal processes refuse even an elevated, debug-enabled token.
    }
    const Result<native::ProcessTimes> times = handle->Times();
    ASSERT_TRUE(times);
    EXPECT_EQ(row->key.create_time, times->create) << "PID " << process.pid;
    ++create_times;
  }
  RecordProperty("compared", static_cast<int>(compared));
  RecordProperty("create_times_compared", static_cast<int>(create_times));
  EXPECT_GT(compared, 0U);
  EXPECT_GT(create_times, 0U);
}

// With SeDebugPrivilege enabled, as qi.exe and qinternals.exe run elevated.
TEST(SnapshotAdminTest, KernelDriversHaveBasesAndSizes) {
  const Result<native::ScopedPrivilege> debug =
      native::ScopedPrivilege::Enable(native::Privilege::kDebug);
  ASSERT_TRUE(debug.has_value()) << debug.error().ToString();
  ModuleSnapshotter snapshotter(ModuleSources{
      .processes = std::make_unique<NtProcessList>(),
      .opener = std::make_unique<NativeProcessOpener>(),
      .loader = std::make_unique<PebLoaderWalk>(std::make_shared<workers::DirectProcessReads>()),
      .image_flags = std::make_unique<NtImageFlags>(),
      .drivers = std::make_unique<NativeKernelDriverList>(),
      .headers = std::make_unique<FileHeaderReader>(),
      .system_views = std::make_unique<UnavailableSystemViews>(L"not read here")});
  const std::optional<std::shared_ptr<const ModuleSnapshot>> snapshot = ValueOf(
      snapshotter.TakeModules(ModuleScope{.pid = kSystemPid, .process = {}}, std::stop_token()));
  ASSERT_TRUE(snapshot.has_value());
  const auto kernel = std::ranges::find_if((*snapshot)->rows, [](const ModuleRow& row) {
    return native::ContainsIgnoringCase(row.nt_path, L"ntoskrnl.exe");
  });
  ASSERT_NE(kernel, (*snapshot)->rows.end());
  EXPECT_NE(kernel->base, 0U);
  EXPECT_GT(kernel->size, 0U);
  EXPECT_NE(kernel->relocation, Relocation::kUnknown);
}

// Elevated, as P4c measured: a protected process (csrss.exe) opens with
// PROCESS_QUERY_LIMITED_INFORMATION and lists its regions, its images marked kProtected (P4 L8).
TEST(SnapshotAdminTest, AProtectedProcessKeepsItsRegionsWithoutLoaderFields) {
  const Result<native::ScopedPrivilege> debug =
      native::ScopedPrivilege::Enable(native::Privilege::kDebug);
  ASSERT_TRUE(debug.has_value()) << debug.error().ToString();
  ModuleSnapshotter snapshotter(ModuleSources{
      .processes = std::make_unique<NtProcessList>(),
      .opener = std::make_unique<NativeProcessOpener>(),
      .loader = std::make_unique<PebLoaderWalk>(std::make_shared<workers::DirectProcessReads>()),
      .image_flags = std::make_unique<NtImageFlags>(),
      .drivers = std::make_unique<NativeKernelDriverList>(),
      .headers = std::make_unique<FileHeaderReader>(),
      .system_views = std::make_unique<UnavailableSystemViews>(L"not read here")});
  const std::optional<std::shared_ptr<const ModuleSnapshot>> snapshot =
      ValueOf(snapshotter.TakeModules(ModuleScope{.pid = std::nullopt, .process = L"csrss.exe"},
                                      std::stop_token()));
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_FALSE((*snapshot)->processes.empty());
  for (const ModuleProcess& process : (*snapshot)->processes) {
    EXPECT_TRUE(process.protected_process) << process.key.pid;
    EXPECT_TRUE(process.failure.empty()) << process.failure;
  }
  const auto images = std::ranges::count((*snapshot)->rows, ModuleKind::kImage, &ModuleRow::kind);
  EXPECT_GT(images, 0);
  for (const ModuleRow& row : (*snapshot)->rows) {
    if (row.kind == ModuleKind::kImage) {
      EXPECT_EQ(row.loader_reason, LoaderReason::kProtected) << row.nt_path;
    }
  }
  snapshotter.ReleaseHandles();
}

// Keeps the last read of `inner`, for a failure message.
class KeptViews final : public SystemViews {
 public:
  KeptViews(std::unique_ptr<SystemViews> inner, std::shared_ptr<etw::RundownViews> last)
      : inner_(std::move(inner)), last_(std::move(last)) {}
  [[nodiscard]] Result<etw::RundownViews> Read(const std::stop_token& stop,
                                               std::chrono::milliseconds reuse) override {
    Result<etw::RundownViews> read = inner_->Read(stop, reuse);
    if (read) {
      *last_ = *read;
    }
    return read;
  }

 private:
  std::unique_ptr<SystemViews> inner_;
  std::shared_ptr<etw::RundownViews> last_;
};

// The views come from ChooseSystemViews, as the module service takes them: mapped rows of System
// with a path, beside its drivers, and nothing missing but nameless views. The rundown's report is
// printed.
TEST(SnapshotAdminTest, SystemListsItsNamedViewsFromTheRundown) {
  test_support::RecordingLogSink log(true);
  workers::Workers workers({}, log);
  auto last = std::make_shared<etw::RundownViews>();
  {
    ModuleSnapshotter snapshotter(ModuleSources{
        .processes = std::make_unique<NtProcessList>(),
        .opener = std::make_unique<NativeProcessOpener>(),
        .loader = std::make_unique<PebLoaderWalk>(std::make_shared<workers::DirectProcessReads>()),
        .image_flags = std::make_unique<NtImageFlags>(),
        .drivers = std::make_unique<NativeKernelDriverList>(),
        .headers = std::make_unique<FileHeaderReader>(),
        .system_views = std::make_unique<KeptViews>(ChooseSystemViews(workers, log), last)});
    const std::optional<std::shared_ptr<const ModuleSnapshot>> snapshot = ValueOf(
        snapshotter.TakeModules(ModuleScope{.pid = kSystemPid, .process = {}}, std::stop_token()));
    ASSERT_TRUE(snapshot.has_value());
    test_support::PrintRundownReport(*last, kSystemPid);
    ASSERT_EQ((*snapshot)->processes.size(), 1U);
    EXPECT_EQ((*snapshot)->processes.front().views, SystemViewsRead::kRead)
        << (*snapshot)->processes.front().views_failure << "\n"
        << test_support::RundownReport(*last, kSystemPid);
    const auto views = std::ranges::count((*snapshot)->rows, ModuleKind::kMapped, &ModuleRow::kind);
    RecordProperty("system_views", static_cast<int>(views));
    EXPECT_GT(views, 0) << test_support::RundownReport(*last, kSystemPid);
    for (const ModuleRow& row : (*snapshot)->rows) {
      if (row.kind == ModuleKind::kMapped) {
        EXPECT_FALSE(row.nt_path.empty());
        EXPECT_EQ(row.loader_reason, LoaderReason::kNotListed);
      }
    }
    EXPECT_TRUE(std::ranges::is_sorted((*snapshot)->rows, {}, &ModuleRow::base));
  }
  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_TRUE(test_support::QiThreadsAfter(std::chrono::seconds(30)).empty());
}

// A local link to a file on this computer's administrative share: its headers are not read, those
// of the file at a local path and through a local link are.
TEST(SnapshotAdminTest, ALocalLinkToAShareGivesNoHeaders) {
  const test_support::ScopedTempDir dir;
  const std::filesystem::path image =
      std::filesystem::path(ValueOf(native::WindowsDirectory()).value_or(std::wstring())) /
      L"System32" / L"ntdll.dll";
  std::wstring shared = L"\\\\localhost\\" + image.wstring();
  shared.replace(shared.find(L':'), 1, L"$");
  std::error_code error;
  if (!std::filesystem::exists(shared, error)) {
    GTEST_SKIP() << "no administrative share: " << error.message();
  }
  const std::filesystem::path local_link = dir.path() / L"local.dll";
  const std::filesystem::path share_link = dir.path() / L"share.dll";
  std::filesystem::create_symlink(image, local_link);
  std::filesystem::create_symlink(shared, share_link);
  FileHeaderReader reader;
  EXPECT_TRUE(reader.Read(image.wstring()));
  EXPECT_TRUE(reader.Read(local_link.wstring()));
  const Result<pe::ImageHeaders> refused = reader.Read(share_link.wstring());
  ASSERT_FALSE(refused);
  constexpr std::uint32_t kErrorNotSupported = 50;
  EXPECT_EQ(refused.error().code(), kErrorNotSupported) << refused.error().ToString();
}

}  // namespace
}  // namespace qi::snapshot
