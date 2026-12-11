// ProcessHandleCache and ProcessSnapshotter through fake sources: PID reuse, failures recorded
// once, release when a key leaves, diffs, deltas and the Interrupts row.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "fake_sources.h"
#include "qi/snapshot/account_names.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/test_support/result_value.h"

namespace qi::snapshot {
namespace {

using test_support::ValueOf;

constexpr std::uint32_t kErrorInternal = 1359;     // ERROR_INTERNAL_ERROR
constexpr std::uint64_t kSystemTick = 10'000'000;  // One second of one processor.

// A process list a test scripts one Take at a time.
struct Script {
  std::vector<RawProcesses> takes;
  std::size_t next = 0;
};

class FakeProcessList final : public ProcessList {
 public:
  explicit FakeProcessList(std::shared_ptr<Script> script) : script_(std::move(script)) {}
  [[nodiscard]] Result<RawProcesses> Take(ProcessHandleCache& /*handles*/) override {
    return script_->takes.at(script_->next++);
  }

 private:
  std::shared_ptr<Script> script_;
};

class FakeProcessors final : public ProcessorSource {
 public:
  [[nodiscard]] Result<std::vector<native::ProcessorCounters>> Counters() override {
    ++reads_;
    constexpr std::uint64_t kDpc = 100;
    constexpr std::uint64_t kInterrupt = 50;
    return std::vector<native::ProcessorCounters>{
        native::ProcessorCounters{.idle = 0,
                                  .kernel = 0,
                                  .user = 0,
                                  .dpc = kDpc * reads_,
                                  .interrupt = kInterrupt * reads_,
                                  .interrupt_count = reads_,
                                  .dpc_count = 2 * reads_}};
  }

 private:
  std::uint64_t reads_ = 0;
};

[[nodiscard]] native::SystemProcessRecord Record(const ProcessKey& key, std::uint32_t parent = 0) {
  native::SystemProcessRecord record;
  record.pid = key.pid;
  record.create_time = key.create_time;
  record.parent_pid = parent;
  return record;
}

[[nodiscard]] RawProcesses Raw(const std::vector<native::SystemProcessRecord>& records,
                               std::uint64_t system_time, std::chrono::seconds at) {
  RawProcesses raw{.rows = {},
                   .system_times = {.idle = 0, .kernel = system_time, .user = 0},
                   .taken = std::chrono::steady_clock::time_point(at),
                   .buffer_bytes = 0};
  for (const native::SystemProcessRecord& record : records) {
    raw.rows.push_back(RowOfRecord(record));
  }
  return raw;
}

// The row of `key`, or an empty row after a test failure.
[[nodiscard]] const ProcessRow& RowOf(const ProcessSnapshot& snapshot, const ProcessKey& key) {
  static const ProcessRow kMissing;
  const ProcessRow* row = snapshot.Find(key);
  if (row == nullptr) {
    ADD_FAILURE() << "no row for PID " << key.pid << ", created " << key.create_time;
    return kMissing;
  }
  return *row;
}

// The error code of a requested column that failed; 0 when it is absent or succeeded.
template <typename T>
[[nodiscard]] std::uint32_t ErrorCode(const std::optional<Result<T>>& column) {
  return column && !*column ? column->error().code() : 0;
}

[[nodiscard]] AccountLookup MockLookup() {
  return [](std::span<const std::byte> /*sid*/) -> Result<std::wstring> {
    return std::wstring(L"MOCK\\user");
  };
}

TEST(HandleCacheTest, AReusedPidIsANewKey) {
  auto system = std::make_shared<FakeSystem>();
  system->create_times[kMockPid] = kFirstCreate;
  ProcessHandleCache cache(std::make_unique<FakeOpener>(system));
  const ProcessKey first{.pid = kMockPid, .create_time = kFirstCreate};
  const ProcessKey second{.pid = kMockPid, .create_time = kSecondCreate};

  EXPECT_TRUE(ValueOf(cache.Get(first, native::ProcessAccess::kQueryLimited)));
  EXPECT_TRUE(ValueOf(cache.Get(first, native::ProcessAccess::kQueryLimited)));
  EXPECT_EQ(system->opens, 1U);

  // The PID now names a later process: the old key's open is refused, the new key opens.
  system->create_times[kMockPid] = kSecondCreate;
  const std::vector<ProcessKey> live = {second};
  cache.Retain(live);
  EXPECT_EQ(system->open_handles, 0U);
  const Result<std::shared_ptr<OpenedProcess>> stale =
      cache.Get(first, native::ProcessAccess::kQueryLimited);
  ASSERT_FALSE(stale);
  EXPECT_EQ(system->open_handles, 0U);
  EXPECT_TRUE(ValueOf(cache.Get(second, native::ProcessAccess::kQueryLimited)));
  EXPECT_EQ(system->opens, 3U);
  EXPECT_EQ(system->open_handles, 1U);
}

TEST(HandleCacheTest, AFailedOpenIsRecordedOncePerKeyAndAccess) {
  auto system = std::make_shared<FakeSystem>();
  system->create_times[kMockPid] = kFirstCreate;
  system->denied[kMockPid] = kErrorAccessDenied;
  ProcessHandleCache cache(std::make_unique<FakeOpener>(system));
  const ProcessKey key{.pid = kMockPid, .create_time = kFirstCreate};
  for (int i = 0; i < 3; ++i) {
    const Result<std::shared_ptr<OpenedProcess>> denied =
        cache.Get(key, native::ProcessAccess::kQueryLimited);
    ASSERT_FALSE(denied);
    EXPECT_EQ(denied.error().code(), kErrorAccessDenied);
  }
  EXPECT_EQ(system->opens, 1U);
  // PROCESS_VM_READ is a separate open, recorded on its own.
  EXPECT_FALSE(cache.Get(key, native::ProcessAccess::kQueryLimitedAndVmRead));
  EXPECT_FALSE(cache.Get(key, native::ProcessAccess::kQueryLimitedAndVmRead));
  EXPECT_EQ(system->opens, 2U);
}

TEST(HandleCacheTest, ClearReleasesEveryHandle) {
  auto system = std::make_shared<FakeSystem>();
  system->create_times[kMockPid] = kFirstCreate;
  system->create_times[kOtherPid] = kFirstCreate;
  ProcessHandleCache cache(std::make_unique<FakeOpener>(system));
  const ProcessKey a{.pid = kMockPid, .create_time = kFirstCreate};
  const ProcessKey b{.pid = kOtherPid, .create_time = kFirstCreate};
  std::shared_ptr<OpenedProcess> held =
      cache.Get(a, native::ProcessAccess::kQueryLimited).value_or(nullptr);
  ASSERT_NE(held, nullptr);
  EXPECT_TRUE(ValueOf(cache.Get(b, native::ProcessAccess::kQueryLimitedAndVmRead)));
  EXPECT_EQ(cache.size(), 2U);
  cache.Clear();
  EXPECT_EQ(cache.size(), 0U);
  // A caller's reference keeps its handle until it lets go.
  EXPECT_EQ(system->open_handles, 1U);
  held.reset();
  EXPECT_EQ(system->open_handles, 0U);
}

// A lookup that throws is that SID's failure; the next SID is still looked up.
TEST(AccountNamesTest, AThrowingLookupFailsOnlyItsSid) {
  const native::UserSid first{.binary = {std::byte{1}}, .text = L"S-1-5-21-0-0-0-1"};
  const native::UserSid second{.binary = {std::byte{2}}, .text = L"S-1-5-21-0-0-0-2"};
  AccountNames names([](std::span<const std::byte> sid) -> Result<std::wstring> {
    if (sid.front() == std::byte{1}) {
      throw std::runtime_error("mock lookup failure");
    }
    return std::wstring(L"MOCK\\user");
  });
  EXPECT_FALSE(names.Find(first));
  EXPECT_FALSE(names.Find(second));
  names.ResolvePending(std::stop_token());
  EXPECT_FALSE(names.HasPending());
  const Result<std::wstring> failed =
      names.Find(first).value_or(Result<std::wstring>(std::wstring(L"still pending")));
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error().code(), kErrorInternal);
  EXPECT_EQ(names.Find(second), std::optional<Result<std::wstring>>(std::wstring(L"MOCK\\user")));
}

TEST(SnapshotterTest, ThroughTheCacheAPidReuseOpensOnceForEachKey) {
  auto system = std::make_shared<FakeSystem>();
  auto script = std::make_shared<Script>();
  using std::chrono::seconds;
  script->takes = {
      Raw({Record({.pid = kMockPid, .create_time = kFirstCreate})}, kSystemTick, seconds(1)),
      Raw({Record({.pid = kMockPid, .create_time = kFirstCreate})}, 2 * kSystemTick, seconds(2)),
      Raw({Record({.pid = kMockPid, .create_time = kSecondCreate})}, 3 * kSystemTick, seconds(3)),
      Raw({Record({.pid = kMockPid, .create_time = kSecondCreate})}, 4 * kSystemTick, seconds(4))};
  ProcessSnapshotter snapshotter(
      std::make_unique<FakeProcessList>(script), std::make_unique<FakeProcessors>(),
      std::make_unique<FakeOpener>(system), MockLookup(),
      std::make_unique<UnavailableGuiResources>(), std::make_unique<NativeServiceList>());
  const ColumnSet user = ColumnSet().With(Column::kUser);
  const std::stop_token stop;
  system->create_times[kMockPid] = kFirstCreate;
  EXPECT_TRUE(ValueOf(snapshotter.Take(user, stop)));
  EXPECT_TRUE(ValueOf(snapshotter.Take(user, stop)));
  EXPECT_EQ(system->opens, 1U);
  system->create_times[kMockPid] = kSecondCreate;
  const Result<std::shared_ptr<const ProcessSnapshot>> reused = snapshotter.Take(user, stop);
  ASSERT_TRUE(reused);
  EXPECT_EQ(system->opens, 2U);
  EXPECT_EQ(system->open_handles, 1U);
  EXPECT_FALSE(RowOf(**reused, {.pid = kMockPid, .create_time = kSecondCreate}).cpu_percent)
      << "a new key has no previous sample";
  EXPECT_TRUE(ValueOf(snapshotter.Take(user, stop)));
  EXPECT_EQ(system->opens, 2U);
  snapshotter.ReleaseHandles();
  EXPECT_EQ(system->open_handles, 0U);
}

// The image path and the GUI object counts through fakes: no open, read or count without its
// column; the path read once per process, the counts on every snapshot.
TEST(SnapshotterTest, StateColumnsOnlyWhenRequested) {
  auto system = std::make_shared<FakeSystem>();
  system->create_times[kMockPid] = kFirstCreate;
  auto calls = std::make_shared<std::uint32_t>(0);
  auto script = std::make_shared<Script>();
  const ProcessKey key{.pid = kMockPid, .create_time = kFirstCreate};
  for (int tick = 1; tick <= 4; ++tick) {
    script->takes.push_back(Raw({Record({.pid = kIdlePid, .create_time = 0}), Record(key)},
                                static_cast<std::uint64_t>(tick) * kSystemTick,
                                std::chrono::seconds(tick)));
  }
  ProcessSnapshotter snapshotter(
      std::make_unique<FakeProcessList>(script), std::make_unique<FakeProcessors>(),
      std::make_unique<FakeOpener>(system), MockLookup(), std::make_unique<FakeGuiResources>(calls),
      std::make_unique<FakeServices>(system));
  const std::stop_token stop;
  const Result<std::shared_ptr<const ProcessSnapshot>> none = snapshotter.Take(ColumnSet(), stop);
  ASSERT_TRUE(none);
  EXPECT_FALSE(RowOf(**none, key).image_path || RowOf(**none, key).gui_objects);
  EXPECT_FALSE(RowOf(**none, key).in_job || RowOf(**none, key).package ||
               RowOf(**none, key).protection || RowOf(**none, key).services);
  EXPECT_EQ(system->opens + system->path_reads + *calls, 0U);
  EXPECT_EQ(
      system->job_reads + system->package_reads + system->protection_reads + system->service_reads,
      0U);

  const ColumnSet columns = ColumnSet()
                                .With(Column::kImagePath)
                                .With(Column::kGuiObjects)
                                .With(Column::kJob)
                                .With(Column::kPackage)
                                .With(Column::kProtection)
                                .With(Column::kServices);
  ASSERT_TRUE(ValueOf(snapshotter.Take(columns, stop)));
  const Result<std::shared_ptr<const ProcessSnapshot>> second = snapshotter.Take(columns, stop);
  ASSERT_TRUE(second);
  const ProcessRow& row = RowOf(**second, key);
  EXPECT_EQ(row.image_path, Result<std::wstring>(L"C:\\mock\\100.exe"));
  EXPECT_EQ(row.gui_objects,
            Result<GuiObjectCounts>(GuiObjectCounts{.gdi = kFakeGdiObjects, .user = 2}))
      << "counted on each snapshot";
  EXPECT_EQ(row.in_job, Result<bool>(true));
  EXPECT_EQ(row.package, Result<std::wstring>(L"Mock.Package_1.0.0.0_x64__mock"));
  EXPECT_EQ(row.protection,
            Result<native::ProtectionLevel>(native::ProtectionLevel::kAntimalwareLight));
  EXPECT_EQ(row.services,
            Result<std::vector<std::wstring>>(std::vector<std::wstring>{L"mocksvc1", L"mocksvc2"}));
  EXPECT_EQ(system->path_reads, 1U) << "kept for the process's life";
  EXPECT_EQ(system->package_reads, 1U);
  EXPECT_EQ(system->protection_reads, 1U);
  EXPECT_EQ(system->job_reads, 2U) << "a process can join a job later";
  EXPECT_EQ(system->service_reads, 2U) << "one read for every row";
  EXPECT_FALSE(RowOf(**second, {.pid = kIdlePid, .create_time = 0}).gui_objects);

  ASSERT_TRUE(ValueOf(snapshotter.Take(ColumnSet(), stop)));
  EXPECT_EQ(*calls, 2U) << "a column no longer requested is not read";
}

// A process that cannot be opened keeps its row: each requested column carries the open's error.
TEST(SnapshotterTest, ARefusedOpenIsTheColumnsError) {
  auto system = std::make_shared<FakeSystem>();
  system->denied[kMockPid] = kErrorAccessDenied;
  auto script = std::make_shared<Script>();
  const ProcessKey key{.pid = kMockPid, .create_time = kFirstCreate};
  script->takes.push_back(Raw({Record(key)}, kSystemTick, std::chrono::seconds(1)));
  ProcessSnapshotter snapshotter(
      std::make_unique<FakeProcessList>(script), std::make_unique<FakeProcessors>(),
      std::make_unique<FakeOpener>(system), MockLookup(),
      std::make_unique<FakeGuiResources>(std::make_shared<std::uint32_t>(0)),
      std::make_unique<FakeServices>(system));
  const Result<std::shared_ptr<const ProcessSnapshot>> taken = snapshotter.Take(
      ColumnSet().With(Column::kImagePath).With(Column::kGuiObjects).With(Column::kServices),
      std::stop_token());
  ASSERT_TRUE(taken);
  const ProcessRow& row = RowOf(**taken, key);
  EXPECT_EQ(ErrorCode(row.image_path), kErrorAccessDenied);
  EXPECT_EQ(ErrorCode(row.gui_objects), kErrorAccessDenied);
  EXPECT_TRUE(row.open_error);
  EXPECT_TRUE(row.services && *row.services) << "read without opening the process";
}

TEST(GuiResourcesTest, UnavailableReportsAnErrorForEveryRow) {
  auto system = std::make_shared<FakeSystem>();
  system->create_times[kMockPid] = kFirstCreate;
  system->create_times[kOtherPid] = kSecondCreate;
  auto script = std::make_shared<Script>();
  script->takes.push_back(Raw({Record({.pid = kMockPid, .create_time = kFirstCreate}),
                               Record({.pid = kOtherPid, .create_time = kSecondCreate})},
                              kSystemTick, std::chrono::seconds(1)));
  ProcessSnapshotter snapshotter(
      std::make_unique<FakeProcessList>(script), std::make_unique<FakeProcessors>(),
      std::make_unique<FakeOpener>(system), MockLookup(),
      std::make_unique<UnavailableGuiResources>(), std::make_unique<NativeServiceList>());
  const Result<std::shared_ptr<const ProcessSnapshot>> taken =
      snapshotter.Take(ColumnSet().With(Column::kGuiObjects), std::stop_token());
  ASSERT_TRUE(taken);
  std::size_t processes = 0;
  for (const ProcessRow& row : (*taken)->rows) {
    if (row.kind != RowKind::kProcess) {
      continue;
    }
    ++processes;
    EXPECT_EQ(ErrorCode(row.gui_objects), kErrorNotSupported);
  }
  EXPECT_EQ(processes, 2U);
}

TEST(SnapshotterTest, DeltasAreUnknownUntilASecondSnapshot) {
  auto system = std::make_shared<FakeSystem>();
  auto script = std::make_shared<Script>();
  using std::chrono::seconds;
  native::SystemProcessRecord busy = Record({.pid = kMockPid, .create_time = kFirstCreate});
  script->takes.push_back(Raw({busy}, kSystemTick, seconds(1)));
  busy.kernel_time = kSystemTick / 4;  // A quarter of the system's time in the next second.
  constexpr std::uint64_t kBytes = 2048;
  busy.io.read_bytes = kBytes;
  script->takes.push_back(Raw({busy}, 2 * kSystemTick, seconds(2)));
  ProcessSnapshotter snapshotter(
      std::make_unique<FakeProcessList>(script), std::make_unique<FakeProcessors>(),
      std::make_unique<FakeOpener>(system), MockLookup(),
      std::make_unique<UnavailableGuiResources>(), std::make_unique<NativeServiceList>());
  const std::stop_token stop;
  const Result<std::shared_ptr<const ProcessSnapshot>> first = snapshotter.Take(ColumnSet(), stop);
  ASSERT_TRUE(first);
  for (const ProcessRow& row : (*first)->rows) {
    EXPECT_FALSE(row.cpu_percent);
    EXPECT_FALSE(row.io_bytes_per_second);
    EXPECT_FALSE(row.user) << "not requested";
  }
  const Result<std::shared_ptr<const ProcessSnapshot>> second = snapshotter.Take(ColumnSet(), stop);
  ASSERT_TRUE(second);
  const ProcessRow& row = RowOf(**second, {.pid = kMockPid, .create_time = kFirstCreate});
  constexpr double kQuarter = 25.0;
  EXPECT_DOUBLE_EQ(row.cpu_percent.value_or(-1), kQuarter);
  EXPECT_EQ(row.io_bytes_per_second, kBytes);
  EXPECT_EQ(system->opens, 0U) << "no column needed a handle";
}

TEST(SnapshotterTest, PseudoRowsParentsAndDiff) {
  auto system = std::make_shared<FakeSystem>();
  auto script = std::make_shared<Script>();
  using std::chrono::seconds;
  constexpr std::uint64_t kBoot = 500;
  const native::SystemProcessRecord idle = Record({.pid = kIdlePid, .create_time = 0});
  const native::SystemProcessRecord system_process =
      Record({.pid = kSystemPid, .create_time = kBoot});
  // A child whose parent PID was reused by a later process: no parent link.
  script->takes.push_back(
      Raw({idle, system_process, Record({.pid = kMockPid, .create_time = kFirstCreate}, kSystemPid),
           Record({.pid = kOtherPid, .create_time = kFirstCreate}, kMockPid)},
          kSystemTick, seconds(1)));
  script->takes.push_back(
      Raw({idle, system_process, Record({.pid = kOtherPid, .create_time = kFirstCreate}, kMockPid),
           Record({.pid = kMockPid, .create_time = kSecondCreate}, kSystemPid)},
          2 * kSystemTick, seconds(2)));
  ProcessSnapshotter snapshotter(
      std::make_unique<FakeProcessList>(script), std::make_unique<FakeProcessors>(),
      std::make_unique<FakeOpener>(system), MockLookup(),
      std::make_unique<UnavailableGuiResources>(), std::make_unique<NativeServiceList>());
  const std::stop_token stop;
  const Result<std::shared_ptr<const ProcessSnapshot>> before = snapshotter.Take(ColumnSet(), stop);
  const Result<std::shared_ptr<const ProcessSnapshot>> after = snapshotter.Take(ColumnSet(), stop);
  ASSERT_TRUE(before && after);

  const ProcessKey system_key{.pid = kSystemPid, .create_time = kBoot};
  const ProcessKey interrupts_key{.pid = kInterruptsPid, .create_time = 0};
  const ProcessRow& interrupts = RowOf(**after, interrupts_key);
  EXPECT_EQ(interrupts.kind, RowKind::kInterrupts);
  EXPECT_EQ(interrupts.parent, system_key);
  EXPECT_TRUE(interrupts.interrupts);
  EXPECT_TRUE(interrupts.cpu_percent);
  EXPECT_EQ(RowOf(**after, {.pid = kIdlePid, .create_time = 0}).kind, RowKind::kIdle);
  EXPECT_EQ(RowOf(**after, system_key).kind, RowKind::kSystem);
  EXPECT_FALSE(RowOf(**after, system_key).parent) << "System is a root";

  const ProcessKey child{.pid = kOtherPid, .create_time = kFirstCreate};
  const ProcessKey old_parent{.pid = kMockPid, .create_time = kFirstCreate};
  const ProcessKey new_process{.pid = kMockPid, .create_time = kSecondCreate};
  EXPECT_EQ(RowOf(**before, child).parent, old_parent);
  EXPECT_FALSE(RowOf(**after, child).parent) << "the parent PID now names a later process";
  EXPECT_EQ(RowOf(**after, new_process).parent, system_key);

  const ProcessDiff diff = Diff(**before, **after);
  EXPECT_EQ(diff.added, std::vector<ProcessKey>{new_process});
  EXPECT_EQ(diff.exited, std::vector<ProcessKey>{old_parent});
  // The child lost its parent link; Interrupts' counters moved.
  EXPECT_NE(std::ranges::find(diff.changed, child), diff.changed.end());
  EXPECT_NE(std::ranges::find(diff.changed, interrupts_key), diff.changed.end());
}

// A create time of 0 (Toolhelp32, a process not opened) links no edge: an unopened child of an
// opened parent is a root, and a child whose parent PID names an unopened process is not linked
// to it. A parent PID of 4 links to System whatever the create times.
TEST(SnapshotterTest, ACreateTimeOfZeroLinksNoParent) {
  auto system = std::make_shared<FakeSystem>();
  auto script = std::make_shared<Script>();
  constexpr std::uint32_t kUnopenedChild = 300;
  constexpr std::uint32_t kChildOfUnopened = 400;
  script->takes.push_back(
      Raw({Record({.pid = kSystemPid, .create_time = 0}),
           Record({.pid = kMockPid, .create_time = kFirstCreate}, kSystemPid),
           Record({.pid = kUnopenedChild, .create_time = 0}, kMockPid),
           Record({.pid = kOtherPid, .create_time = 0}, kSystemPid),
           Record({.pid = kChildOfUnopened, .create_time = kSecondCreate}, kOtherPid)},
          kSystemTick, std::chrono::seconds(1)));
  ProcessSnapshotter snapshotter(
      std::make_unique<FakeProcessList>(script), std::make_unique<FakeProcessors>(),
      std::make_unique<FakeOpener>(system), MockLookup(),
      std::make_unique<UnavailableGuiResources>(), std::make_unique<NativeServiceList>());
  const Result<std::shared_ptr<const ProcessSnapshot>> taken =
      snapshotter.Take(ColumnSet(), std::stop_token());
  ASSERT_TRUE(taken);
  const ProcessKey system_key{.pid = kSystemPid, .create_time = 0};
  EXPECT_FALSE(RowOf(**taken, {.pid = kUnopenedChild, .create_time = 0}).parent)
      << "an unopened child of an opened parent";
  EXPECT_FALSE(RowOf(**taken, {.pid = kChildOfUnopened, .create_time = kSecondCreate}).parent)
      << "the parent PID names an unopened process";
  EXPECT_EQ(RowOf(**taken, {.pid = kMockPid, .create_time = kFirstCreate}).parent, system_key);
  EXPECT_EQ(RowOf(**taken, {.pid = kOtherPid, .create_time = 0}).parent, system_key);
}

}  // namespace
}  // namespace qi::snapshot
