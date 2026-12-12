// Process snapshots of this system: this process and a child it starts, the counters against the
// documented per-process calls, the User column, the buffer growth path and the handle cache's
// release when the child exits.

#include "qi/snapshot/process_snapshot.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/native/probes.h"
#include "qi/native/processes.h"
#include "qi/native/text.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/suspended_child.h"

namespace qi::snapshot {
namespace {

using test_support::HandleCountGuard;
using test_support::SuspendedChild;
using test_support::ValueOf;

constexpr std::optional<std::int64_t> kUnchanged = 0;
constexpr double kAllProcessors = 100.0;
constexpr std::chrono::milliseconds kTickBound{2000};

// GetSystemTimes and the per-processor times advance on the clock tick (15.6 ms by default): two
// snapshots taken back to back usually read equal totals, and deltas stay unknown. Polls, at
// most kTickBound, until the totals pass `before`.
[[nodiscard]] bool WaitForSystemTimesToPass(const native::SystemTimes& before) {
  const auto deadline = std::chrono::steady_clock::now() + kTickBound;
  while (std::chrono::steady_clock::now() < deadline) {
    const Result<native::SystemTimes> now = native::QuerySystemTimes();
    if (now && now->kernel + now->user > before.kernel + before.user) {
      return true;
    }
    std::this_thread::yield();
  }
  return false;
}

[[nodiscard]] std::uint64_t CreateTimeOf(std::uint32_t pid) {
  const Result<native::ProcessHandle> handle =
      native::ProcessHandle::Open(pid, native::ProcessAccess::kQueryLimited);
  if (!handle) {
    return 0;
  }
  return ValueOf(handle->Times()).value_or(native::ProcessTimes{}).create;
}

[[nodiscard]] std::unique_ptr<ProcessSnapshotter> RealSnapshotter(
    std::unique_ptr<ProcessList> list = std::make_unique<NtProcessList>()) {
  return std::make_unique<ProcessSnapshotter>(
      std::move(list), std::make_unique<NtProcessorSource>(),
      std::make_unique<NativeProcessOpener>(), NativeAccountLookup(),
      std::make_unique<UnavailableGuiResources>(), std::make_unique<NativeServiceList>());
}

// One read of each documented per-process call.
struct DocumentedReads {
  native::ProcessTimes times;
  native::ProcessMemory memory;
  std::uint32_t handles = 0;
  native::IoCounters io;
};

// nullopt when a call fails.
[[nodiscard]] std::optional<DocumentedReads> Read(const native::ProcessHandle& handle) {
  const Result<native::ProcessTimes> times = handle.Times();
  const Result<native::ProcessMemory> memory = handle.Memory();
  const Result<std::uint32_t> handles = handle.HandleCount();
  const Result<native::IoCounters> io = handle.Io();
  if (!times || !memory || !handles || !io) {
    return std::nullopt;
  }
  return DocumentedReads{.times = *times, .memory = *memory, .handles = *handles, .io = *io};
}

// Each counter of `row` lies between the two reads: a counter that only grows lies between them;
// a size lies between their minimum and maximum.
void ExpectBetweenDocumentedReads(const ProcessRow& row, const DocumentedReads& a,
                                  const DocumentedReads& b) {
  const auto between = [](const auto& value, std::uint64_t x, std::uint64_t y) {
    return value && *value >= std::min(x, y) && *value <= std::max(x, y);
  };
  EXPECT_TRUE(between(row.kernel_time, a.times.kernel, b.times.kernel));
  EXPECT_TRUE(between(row.user_time, a.times.user, b.times.user));
  EXPECT_TRUE(between(row.page_faults, a.memory.page_faults, b.memory.page_faults));
  EXPECT_TRUE(between(row.working_set, a.memory.working_set, b.memory.working_set));
  EXPECT_TRUE(between(row.peak_working_set, a.memory.peak_working_set, b.memory.peak_working_set));
  EXPECT_TRUE(between(row.private_bytes, a.memory.private_bytes, b.memory.private_bytes));
  EXPECT_TRUE(between(row.handle_count, a.handles, b.handles));
  ASSERT_TRUE(row.io);
  const native::IoCounters io = row.io.value_or(native::IoCounters{});
  const auto io_between = [](std::uint64_t value, std::uint64_t x, std::uint64_t y) {
    return value >= std::min(x, y) && value <= std::max(x, y);
  };
  EXPECT_TRUE(io_between(io.read_operations, a.io.read_operations, b.io.read_operations));
  EXPECT_TRUE(io_between(io.read_bytes, a.io.read_bytes, b.io.read_bytes));
  EXPECT_TRUE(io_between(io.write_bytes, a.io.write_bytes, b.io.write_bytes));
  EXPECT_TRUE(io_between(io.other_bytes, a.io.other_bytes, b.io.other_bytes));
}

[[nodiscard]] const ProcessRow* RowOfPid(const ProcessSnapshot& snapshot, std::uint32_t pid) {
  const auto row = std::ranges::find_if(
      snapshot.rows, [pid](const ProcessRow& candidate) { return candidate.key.pid == pid; });
  return row == snapshot.rows.end() ? nullptr : &*row;
}

// Takes snapshots until `key` has no row or kTickBound passes, and returns the last. A process
// whose wait has returned can stay in the system process list for a short time (observed once,
// hosted Server 2025 runner under ASan), so a test does not read only the next snapshot.
[[nodiscard]] Result<std::shared_ptr<const ProcessSnapshot>> TakeUntilGone(
    ProcessSnapshotter& snapshotter, const ColumnSet& columns, const ProcessKey& key) {
  const auto deadline = std::chrono::steady_clock::now() + kTickBound;
  while (true) {
    Result<std::shared_ptr<const ProcessSnapshot>> taken =
        snapshotter.Take(columns, std::stop_token());
    if (!taken || (*taken)->Find(key) == nullptr || std::chrono::steady_clock::now() > deadline) {
      return taken;
    }
    std::this_thread::yield();
  }
}

// A child the snapshotter over `list` opened exits with no other handle open: within kTickBound a
// Take has no row for its key, and the cache drops the handle it held.
void ExpectAnExitedChildLeaves(std::unique_ptr<ProcessList> list) {
  SuspendedChild child;
  ASSERT_TRUE(child.started()) << GetLastError();
  const std::unique_ptr<ProcessSnapshotter> snapshotter = RealSnapshotter(std::move(list));
  const ColumnSet user = ColumnSet().With(Column::kUser);
  const Result<std::shared_ptr<const ProcessSnapshot>> before =
      snapshotter->Take(user, std::stop_token());
  ASSERT_TRUE(before) << before.error().ToString();
  const ProcessRow* row = RowOfPid(**before, child.id());
  ASSERT_NE(row, nullptr);
  ASSERT_TRUE(row->user && *row->user) << "the snapshotter holds the child's handle";
  const ProcessKey key = row->key;
  child.End();
  const Result<std::shared_ptr<const ProcessSnapshot>> after =
      TakeUntilGone(*snapshotter, user, key);
  ASSERT_TRUE(after) << after.error().ToString();
  const ProcessRow* left = (*after)->Find(key);
  EXPECT_EQ(left, nullptr) << "threads " << (left != nullptr ? left->thread_count : 0U);
  EXPECT_FALSE(snapshotter->holds(key));
}

TEST(ProcessSnapshotTest, HoldsThisProcessAndAChildWithItsParentAndCreateTime) {
  const SuspendedChild child;
  ASSERT_TRUE(child.started()) << GetLastError();
  const std::unique_ptr<ProcessSnapshotter> snapshotter = RealSnapshotter();
  const Result<std::shared_ptr<const ProcessSnapshot>> snapshot =
      snapshotter->Take(ColumnSet(), std::stop_token());
  ASSERT_TRUE(snapshot);
  const ProcessKey self{.pid = GetCurrentProcessId(),
                        .create_time = CreateTimeOf(GetCurrentProcessId())};
  ASSERT_NE((*snapshot)->Find(self), nullptr);
  const ProcessRow* row = RowOfPid(**snapshot, child.id());
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->key.create_time, CreateTimeOf(child.id()));
  EXPECT_EQ(row->parent_pid, self.pid);
  EXPECT_EQ(row->parent, self);
  EXPECT_TRUE(native::EqualsIgnoringCase(row->name, L"cmd.exe")) << row->name;
  EXPECT_TRUE(std::ranges::is_sorted((*snapshot)->rows, {}, &ProcessRow::key));
}

// Each counter of the suspended child read between two documented reads.
TEST(ProcessSnapshotTest, CountersMatchTheDocumentedCalls) {
  const SuspendedChild child;
  ASSERT_TRUE(child.started()) << GetLastError();
  const Result<native::ProcessHandle> handle =
      native::ProcessHandle::Open(child.id(), native::ProcessAccess::kQueryLimited);
  ASSERT_TRUE(handle);
  const std::optional<DocumentedReads> before = Read(*handle);
  const std::unique_ptr<ProcessSnapshotter> snapshotter = RealSnapshotter();
  const Result<std::shared_ptr<const ProcessSnapshot>> snapshot =
      snapshotter->Take(ColumnSet(), std::stop_token());
  const std::optional<DocumentedReads> after = Read(*handle);
  ASSERT_TRUE(snapshot) << snapshot.error().ToString();
  ASSERT_TRUE(before && after) << "a documented call failed";
  const ProcessRow* row = RowOfPid(**snapshot, child.id());
  ASSERT_NE(row, nullptr);

  ExpectBetweenDocumentedReads(*row, before.value_or(DocumentedReads{}),
                               after.value_or(DocumentedReads{}));
  RecordProperty("child_working_set", std::to_string(row->working_set.value_or(0)));
  RecordProperty("child_handles", std::to_string(row->handle_count.value_or(0)));
}

TEST(ProcessSnapshotTest, TheFirstSnapshotReportsDeltasUnknown) {
  const std::unique_ptr<ProcessSnapshotter> snapshotter = RealSnapshotter();
  const Result<std::shared_ptr<const ProcessSnapshot>> first =
      snapshotter->Take(ColumnSet(), std::stop_token());
  ASSERT_TRUE(first);
  for (const ProcessRow& row : (*first)->rows) {
    EXPECT_FALSE(row.cpu_percent) << row.key.pid;
    EXPECT_FALSE(row.io_bytes_per_second) << row.key.pid;
  }
  const Result<native::SystemTimes> times = native::QuerySystemTimes();
  ASSERT_TRUE(times) << times.error().ToString();
  ASSERT_TRUE(WaitForSystemTimesToPass(*times));
  const Result<std::shared_ptr<const ProcessSnapshot>> second =
      snapshotter->Take(ColumnSet(), std::stop_token());
  ASSERT_TRUE(second);
  const ProcessRow* self = RowOfPid(**second, GetCurrentProcessId());
  ASSERT_NE(self, nullptr);
  ASSERT_TRUE(self->cpu_percent);
  EXPECT_GE(*self->cpu_percent, 0.0);
  EXPECT_LE(*self->cpu_percent, kAllProcessors);
}

TEST(ProcessSnapshotTest, PseudoRowsAreThere) {
  const std::unique_ptr<ProcessSnapshotter> snapshotter = RealSnapshotter();
  const Result<std::shared_ptr<const ProcessSnapshot>> snapshot =
      snapshotter->Take(ColumnSet(), std::stop_token());
  ASSERT_TRUE(snapshot);
  const ProcessRow* idle = RowOfPid(**snapshot, kIdlePid);
  const ProcessRow* system = RowOfPid(**snapshot, kSystemPid);
  const ProcessRow* interrupts = RowOfPid(**snapshot, kInterruptsPid);
  ASSERT_TRUE(idle != nullptr && system != nullptr && interrupts != nullptr);
  EXPECT_EQ(idle->kind, RowKind::kIdle);
  EXPECT_TRUE(idle->name.empty());
  EXPECT_EQ(system->kind, RowKind::kSystem);
  EXPECT_FALSE(system->parent);
  EXPECT_EQ(interrupts->kind, RowKind::kInterrupts);
  EXPECT_EQ(interrupts->parent, system->key);
  EXPECT_GT(interrupts->kernel_time.value_or(0), 0U);
}

TEST(ProcessSnapshotTest, TheUserColumnReadsTheTokenAndLooksUpTheName) {
  const std::unique_ptr<ProcessSnapshotter> snapshotter = RealSnapshotter();
  const ColumnSet user = ColumnSet().With(Column::kUser);
  const Result<std::shared_ptr<const ProcessSnapshot>> first =
      snapshotter->Take(user, std::stop_token());
  ASSERT_TRUE(first);
  const Result<native::UserSid> sid = native::ProcessHandle::Current().User();
  ASSERT_TRUE(sid);
  const ProcessRow* self = RowOfPid(**first, GetCurrentProcessId());
  ASSERT_NE(self, nullptr);
  ASSERT_TRUE(self->user && *self->user);
  EXPECT_EQ((*self->user)->sid, sid->text);
  EXPECT_FALSE((*self->user)->name) << "the lookup waits for ResolveAccounts";
  EXPECT_TRUE(snapshotter->AccountsPending());
  const ProcessRow* idle = RowOfPid(**first, kIdlePid);
  ASSERT_NE(idle, nullptr);
  EXPECT_FALSE(idle->user);

  snapshotter->ResolveAccounts(std::stop_token());
  EXPECT_FALSE(snapshotter->AccountsPending());
  const Result<std::shared_ptr<const ProcessSnapshot>> second =
      snapshotter->Take(user, std::stop_token());
  ASSERT_TRUE(second);
  const ProcessRow* named = RowOfPid(**second, GetCurrentProcessId());
  ASSERT_TRUE(named != nullptr && named->user && *named->user && (*named->user)->name);
  EXPECT_EQ(*(*named->user)->name, native::AccountNameOfSid(sid->binary));
}

TEST(ProcessSnapshotTest, TheBufferGrowthPathGivesTheSameList) {
  NtProcessList small(1);
  ProcessHandleCache cache(std::make_unique<NativeProcessOpener>());
  const Result<RawProcesses> raw = small.Take(cache);
  ASSERT_TRUE(raw);
  EXPECT_GT(raw->buffer_bytes, 1U);
  EXPECT_NE(std::ranges::find(raw->rows, GetCurrentProcessId(),
                              [](const ProcessRow& row) { return row.key.pid; }),
            raw->rows.end());
}

// The real process list cut down to one PID, so the handle cache holds that process only.
class OneProcessList final : public ProcessList {
 public:
  explicit OneProcessList(std::uint32_t pid) : pid_(pid) {}
  [[nodiscard]] Result<RawProcesses> Take(ProcessHandleCache& handles) override {
    Result<RawProcesses> raw = list_.Take(handles);
    if (raw) {
      std::erase_if(raw->rows, [this](const ProcessRow& row) { return row.key.pid != pid_; });
    }
    return raw;
  }

 private:
  NtProcessList list_;
  std::uint32_t pid_;
};

TEST(ProcessSnapshotTest, TheCacheReleasesTheChildsHandleWhenItExits) {
  // Warm-up: the first process creation and token calls open handles the process keeps.
  {
    SuspendedChild warm_up;
    ASSERT_TRUE(warm_up.started()) << GetLastError();
    static_cast<void>(ValueOf(native::ProcessHandle::Current().User()));
  }
  const HandleCountGuard guard;
  {
    SuspendedChild child;
    ASSERT_TRUE(child.started()) << GetLastError();
    const std::unique_ptr<ProcessSnapshotter> snapshotter =
        RealSnapshotter(std::make_unique<OneProcessList>(child.id()));
    const ColumnSet user = ColumnSet().With(Column::kUser);
    const auto before = ValueOf(snapshotter->Take(user, std::stop_token()));
    ASSERT_TRUE(before && *before);
    const ProcessRow* row = RowOfPid(**before, child.id());
    ASSERT_NE(row, nullptr);
    const ProcessKey key = row->key;
    EXPECT_EQ(snapshotter->cached_handles(), 1U);
    child.End();
    ASSERT_TRUE(ValueOf(TakeUntilGone(*snapshotter, user, key)));
    EXPECT_EQ(snapshotter->cached_handles(), 0U);
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

// The child's only open handle is the cache's: the process list leaves out an exited process
// whose object a handle keeps.
TEST(ProcessSnapshotTest, AnExitedChildWithAHeldHandleLeavesTheSnapshot) {
  ExpectAnExitedChildLeaves(std::make_unique<NtProcessList>());
}

// The same with Toolhelp32 as the list, whose counters open every process.
TEST(ToolhelpListTest, AnExitedChildWithAHeldHandleLeavesTheList) {
  ExpectAnExitedChildLeaves(std::make_unique<ToolhelpProcessList>());
}

TEST(ProcessSnapshotTest, TheImagePathIsTheExecutablesFullPath) {
  const std::unique_ptr<ProcessSnapshotter> snapshotter = RealSnapshotter();
  const Result<std::shared_ptr<const ProcessSnapshot>> snapshot =
      snapshotter->Take(ColumnSet().With(Column::kImagePath), std::stop_token());
  ASSERT_TRUE(snapshot) << snapshot.error().ToString();
  const ProcessRow* self = RowOfPid(**snapshot, GetCurrentProcessId());
  ASSERT_NE(self, nullptr);
  ASSERT_TRUE(self->image_path);
  EXPECT_EQ(*self->image_path, native::ProcessHandle::Current().ImagePath());
  const ProcessRow* idle = RowOfPid(**snapshot, kIdlePid);
  ASSERT_NE(idle, nullptr);
  EXPECT_FALSE(idle->image_path);
}

// The class 5 thread records: a child created suspended, and this process, which runs. The
// Toolhelp32 list has none.
TEST(ProcessSnapshotTest, ASuspendedChildReadsSuspended) {
  SuspendedChild child;
  ASSERT_TRUE(child.started());
  const auto suspended = [&child](std::unique_ptr<ProcessList> list) -> std::optional<bool> {
    const auto taken = RealSnapshotter(std::move(list))->Take(ColumnSet(), std::stop_token());
    const ProcessKey key{.pid = child.id(), .create_time = CreateTimeOf(child.id())};
    const ProcessRow* row = taken ? (*taken)->Find(key) : nullptr;
    if (row == nullptr) {
      ADD_FAILURE() << "the child is not listed";
      return std::nullopt;
    }
    return row->suspended;
  };
  // The child's thread runs up to its suspension, which can be after CreateProcessW returned.
  const auto deadline = std::chrono::steady_clock::now() + kTickBound;
  std::optional<bool> state = suspended(std::make_unique<NtProcessList>());
  while (state == false && std::chrono::steady_clock::now() < deadline) {
    state = suspended(std::make_unique<NtProcessList>());
  }
  EXPECT_EQ(state, true);
  EXPECT_EQ(suspended(std::make_unique<ToolhelpProcessList>()), std::nullopt);
  // This process runs the query, so one thread at least is not suspended.
  const auto taken = RealSnapshotter()->Take(ColumnSet(), std::stop_token());
  ASSERT_TRUE(taken);
  const ProcessRow* self = RowOfPid(**taken, GetCurrentProcessId());
  ASSERT_NE(self, nullptr);
  EXPECT_EQ(self->suspended, false);
}

// The state columns of this process and a child assigned to a job, against what the test set up.
TEST(ProcessStateTest, JobPackagedAndProtectedMatchTheDocumentedCalls) {
  SuspendedChild child;
  ASSERT_TRUE(child.started());
  const wil::unique_handle job(CreateJobObjectW(nullptr, nullptr));
  ASSERT_TRUE(job);
  ASSERT_NE(AssignProcessToJobObject(job.get(), child.process()), FALSE);
  const auto taken = RealSnapshotter()->Take(
      ColumnSet().With(Column::kJob).With(Column::kPackage).With(Column::kProtection),
      std::stop_token());
  ASSERT_TRUE(taken);
  const ProcessRow* in_job =
      (*taken)->Find({.pid = child.id(), .create_time = CreateTimeOf(child.id())});
  ASSERT_NE(in_job, nullptr);
  EXPECT_EQ(in_job->in_job, Result<bool>(true));
  const ProcessRow* self = RowOfPid(**taken, GetCurrentProcessId());
  ASSERT_NE(self, nullptr);
  EXPECT_EQ(self->package, Result<std::wstring>(L""));
  EXPECT_EQ(self->protection, Result<native::ProtectionLevel>(native::ProtectionLevel::kNone));
  // csrss.exe is protected; a standard user may not open it.
  const auto csrss = std::ranges::find((*taken)->rows, L"csrss.exe", &ProcessRow::name);
  ASSERT_NE(csrss, (*taken)->rows.end());
  ASSERT_TRUE(csrss->protection);
  const Result<native::ProtectionLevel>& level = *csrss->protection;
  if (level) {
    EXPECT_NE(*level, native::ProtectionLevel::kNone);
  } else {
    EXPECT_TRUE(csrss->open_error) << level.error().ToString();
  }
}

TEST(ProcessSnapshotTest, SourcesFollowTheProbeReport) {
  test_support::RecordingLogSink log;
  native::ProbeReport report = native::RunProbes();
  ProcessHandleCache cache(std::make_unique<NativeProcessOpener>());
  const std::unique_ptr<ProcessList> list = ChooseProcessList(report, log);
  const native::ProbeResult* probe = native::FindProbe(report, native::kSystemProcessProbe);
  ASSERT_NE(probe, nullptr);
  const Result<RawProcesses> raw = list->Take(cache);
  ASSERT_TRUE(raw) << raw.error().ToString();
  EXPECT_EQ(raw->buffer_bytes > 0, probe->status == native::ProbeStatus::kAvailable)
      << "the class 5 list where the probe passed, Toolhelp32 otherwise";
  const native::ProbeReport empty;
  EXPECT_FALSE(ChooseProcessorSource(empty)->Counters());
  EXPECT_FALSE(ChooseSystemIoSource(empty)->Io());
}

// The Toolhelp32 list against the class 5 list read just before it: every process in both under
// one key has the same parent PID and name, and the suspended child its create time and
// counters between documented reads. A process Toolhelp32 could not open has create time 0.
TEST(ProcessSnapshotTest, TheToolhelpListMatchesTheClass5List) {
  const SuspendedChild child;
  ASSERT_TRUE(child.started()) << GetLastError();
  const Result<native::ProcessHandle> handle =
      native::ProcessHandle::Open(child.id(), native::ProcessAccess::kQueryLimited);
  ASSERT_TRUE(handle);
  ProcessHandleCache cache(std::make_unique<NativeProcessOpener>());
  NtProcessList nt;
  ToolhelpProcessList toolhelp;
  const Result<RawProcesses> class5 = nt.Take(cache);
  const std::optional<DocumentedReads> before = Read(*handle);
  const Result<RawProcesses> listed = toolhelp.Take(cache);
  const std::optional<DocumentedReads> after = Read(*handle);
  ASSERT_TRUE(class5) << class5.error().ToString();
  ASSERT_TRUE(listed) << listed.error().ToString();

  std::size_t compared = 0;
  std::size_t unopened = 0;
  for (const ProcessRow& row : listed->rows) {
    if (row.key.pid != kIdlePid && row.key.create_time == 0) {
      ++unopened;
      EXPECT_FALSE(row.kernel_time) << row.key.pid;
      continue;
    }
    const auto same = std::ranges::find(class5->rows, row.key, &ProcessRow::key);
    if (same == class5->rows.end()) {
      continue;  // Started between the two reads.
    }
    ++compared;
    EXPECT_EQ(row.parent_pid, same->parent_pid) << row.key.pid;
    if (row.key.pid != kIdlePid) {
      EXPECT_TRUE(native::EqualsIgnoringCase(row.name, same->name)) << row.name;
    }
  }
  EXPECT_GT(compared, 0U);
  RecordProperty("toolhelp_rows", std::to_string(listed->rows.size()));
  RecordProperty("toolhelp_unopened", std::to_string(unopened));
  RecordProperty("class5_rows", std::to_string(class5->rows.size()));

  const auto row = std::ranges::find(listed->rows, child.id(),
                                     [](const ProcessRow& candidate) { return candidate.key.pid; });
  ASSERT_NE(row, listed->rows.end());
  EXPECT_EQ(row->key.create_time, CreateTimeOf(child.id()));
  EXPECT_EQ(row->parent_pid, GetCurrentProcessId());
  EXPECT_EQ(row->thread_count, 1U);
  ASSERT_TRUE(before && after) << "a documented call failed";
  ExpectBetweenDocumentedReads(*row, before.value_or(DocumentedReads{}),
                               after.value_or(DocumentedReads{}));
}

// The class 5 probe forced unavailable on this system's report: the snapshotter on the list
// ChooseProcessList gives holds this process under its key with its parent link and the User
// column.
TEST(ProcessSnapshotTest, AFailingProbeSelectsToolhelpUnderTheSnapshotter) {
  const SuspendedChild child;
  ASSERT_TRUE(child.started()) << GetLastError();
  test_support::RecordingLogSink log;
  native::ProbeReport report = native::RunProbes();
  for (native::ProbeResult& result : report.results) {
    if (result.interface_name == native::kSystemProcessProbe) {
      result.status = native::ProbeStatus::kUnavailable;
      result.reason = L"forced by the test";
    }
  }
  const std::unique_ptr<ProcessSnapshotter> snapshotter =
      RealSnapshotter(ChooseProcessList(report, log));
  EXPECT_EQ(log.Count(L"Toolhelp32"), 1U);
  const Result<std::shared_ptr<const ProcessSnapshot>> snapshot =
      snapshotter->Take(ColumnSet().With(Column::kUser), std::stop_token());
  ASSERT_TRUE(snapshot) << snapshot.error().ToString();
  const ProcessKey self{.pid = GetCurrentProcessId(),
                        .create_time = CreateTimeOf(GetCurrentProcessId())};
  const ProcessRow* own = (*snapshot)->Find(self);
  ASSERT_NE(own, nullptr);
  ASSERT_TRUE(own->user);
  EXPECT_TRUE(*own->user) << "this process opens its own token";
  EXPECT_FALSE(own->private_working_set) << "Toolhelp32 rows have none";
  const ProcessRow* child_row = RowOfPid(**snapshot, child.id());
  ASSERT_NE(child_row, nullptr);
  EXPECT_EQ(child_row->parent, self);
}

}  // namespace
}  // namespace qi::snapshot
