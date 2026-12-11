// The Toolhelp32 process list through fake Toolhelp32 reads and fake opens: what each row reads,
// the cache reuse, the second listing after a new open, the snapshotter on top, and the choice
// from the probe report.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "fake_sources.h"
#include "qi/native/probes.h"
#include "qi/native/processes.h"
#include "qi/native/system_info.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/result_value.h"

namespace qi::snapshot {
namespace {

using test_support::RecordingLogSink;
using test_support::ValueOf;

constexpr std::uint32_t kThreads = 3;

[[nodiscard]] native::ToolhelpProcess Listed(std::uint32_t pid, std::uint32_t parent,
                                             std::wstring name) {
  return {.pid = pid, .parent_pid = parent, .thread_count = kThreads, .exe_name = std::move(name)};
}

// Toolhelp32 reads that return `listings` in turn, the last one again once they run out.
struct Listings {
  std::vector<std::vector<native::ToolhelpProcess>> listings;
  std::size_t reads = 0;
};

[[nodiscard]] std::unique_ptr<ToolhelpProcessList> ScriptedToolhelp(
    const std::shared_ptr<Listings>& script) {
  return std::make_unique<ToolhelpProcessList>(
      [script]() -> Result<std::vector<native::ToolhelpProcess>> {
        const std::size_t index = std::min(script->reads, script->listings.size() - 1);
        ++script->reads;
        return script->listings.at(index);
      });
}

// Idle, System (denied), kMockPid, and kOtherPid, which exits after its open: the second listing
// lacks it.
[[nodiscard]] std::shared_ptr<FakeSystem> ListedSystem() {
  auto system = std::make_shared<FakeSystem>();
  system->denied[kSystemPid] = kErrorAccessDenied;
  system->create_times[kMockPid] = kFirstCreate;
  system->create_times[kOtherPid] = kSecondCreate;
  return system;
}

[[nodiscard]] std::shared_ptr<Listings> ListedThenExited() {
  const std::vector<native::ToolhelpProcess> remaining{Listed(kIdlePid, 0, L"[System Process]"),
                                                       Listed(kSystemPid, 0, L"System"),
                                                       Listed(kMockPid, kSystemPid, L"mock.exe")};
  std::vector<native::ToolhelpProcess> first = remaining;
  first.push_back(Listed(kOtherPid, kMockPid, L"exited.exe"));
  return std::make_shared<Listings>(Listings{.listings = {first, remaining}, .reads = 0});
}

[[nodiscard]] const ProcessRow* RowOfPid(std::span<const ProcessRow> rows, std::uint32_t pid) {
  const auto row = std::ranges::find(rows, pid, [](const ProcessRow& r) { return r.key.pid; });
  return row == rows.end() ? nullptr : &*row;
}

TEST(ToolhelpListTest, EachRowReadsWhatItsOpenAllows) {
  const std::shared_ptr<FakeSystem> system = ListedSystem();
  ProcessHandleCache cache(std::make_unique<FakeOpener>(system));
  const std::shared_ptr<Listings> script = ListedThenExited();
  const std::unique_ptr<ToolhelpProcessList> list = ScriptedToolhelp(script);
  const Result<RawProcesses> raw = list->Take(cache);
  ASSERT_TRUE(raw) << raw.error().ToString();
  EXPECT_EQ(raw->buffer_bytes, 0U);
  EXPECT_EQ(script->reads, 2U) << "two new opens: a second listing";
  ASSERT_EQ(raw->rows.size(), 3U) << "kOtherPid exited after its open";
  EXPECT_EQ(RowOfPid(raw->rows, kOtherPid), nullptr);

  const ProcessRow* idle = RowOfPid(raw->rows, kIdlePid);
  ASSERT_NE(idle, nullptr);
  EXPECT_TRUE(idle->name.empty());
  EXPECT_EQ(idle->kernel_time, raw->system_times.idle);
  EXPECT_EQ(idle->user_time, std::optional<std::uint64_t>(0));

  const ProcessRow* denied = RowOfPid(raw->rows, kSystemPid);
  ASSERT_NE(denied, nullptr);
  EXPECT_EQ(denied->key.create_time, 0U);
  EXPECT_EQ(denied->name, L"System");
  EXPECT_EQ(denied->thread_count, kThreads);
  EXPECT_FALSE(denied->kernel_time);
  EXPECT_FALSE(denied->working_set);
  EXPECT_FALSE(denied->io);

  const ProcessRow* mock = RowOfPid(raw->rows, kMockPid);
  ASSERT_NE(mock, nullptr);
  EXPECT_EQ(mock->key, (ProcessKey{.pid = kMockPid, .create_time = kFirstCreate}));
  EXPECT_EQ(mock->name, L"mock.exe");
  EXPECT_EQ(mock->parent_pid, kSystemPid);
  EXPECT_EQ(mock->kernel_time, std::optional<std::uint64_t>(kMockPid));
  EXPECT_EQ(mock->working_set, std::optional<std::uint64_t>(kPageBytes * kMockPid));
  EXPECT_EQ(mock->private_bytes, std::optional<std::uint64_t>(kPageBytes * kMockPid));
  EXPECT_EQ(mock->handle_count, std::optional<std::uint32_t>(kFakeHandles));
  EXPECT_EQ(mock->io.value_or(native::IoCounters{}).read_bytes, kMockPid);
  // No documented per-process call reads these cheaply.
  EXPECT_FALSE(mock->private_working_set);
  EXPECT_FALSE(mock->virtual_size);
  EXPECT_FALSE(mock->session_id);
  EXPECT_FALSE(mock->base_priority);

  // A second read reuses the held handles, opens the denied PID again, and with no new open reads
  // no second listing.
  EXPECT_EQ(system->opens, 3U);
  ASSERT_TRUE(ValueOf(list->Take(cache)));
  EXPECT_EQ(system->opens, 4U);
  EXPECT_EQ(script->reads, 3U);
}

// A PID reused between the listing and the open: the row is the new process, named and parented
// as the second listing reads it.
TEST(ToolhelpListTest, ANewOpenTakesItsEntryFromTheSecondListing) {
  const std::shared_ptr<FakeSystem> system = ListedSystem();
  ProcessHandleCache cache(std::make_unique<FakeOpener>(system));
  auto script =
      std::make_shared<Listings>(Listings{.listings = {{Listed(kOtherPid, kMockPid, L"old.exe")},
                                                       {Listed(kOtherPid, kSystemPid, L"new.exe")}},
                                          .reads = 0});
  const Result<RawProcesses> raw = ScriptedToolhelp(script)->Take(cache);
  ASSERT_TRUE(raw) << raw.error().ToString();
  ASSERT_EQ(raw->rows.size(), 1U);
  EXPECT_EQ(raw->rows.front().key, (ProcessKey{.pid = kOtherPid, .create_time = kSecondCreate}));
  EXPECT_EQ(raw->rows.front().name, L"new.exe");
  EXPECT_EQ(raw->rows.front().parent_pid, kSystemPid);
}

// No wall-clock order: a create time later than the clock (the clock set back) keeps its row, on
// the new open and through the held handle.
TEST(ToolhelpListTest, ACreateTimeAfterTheClockKeepsItsRow) {
  auto system = std::make_shared<FakeSystem>();
  system->create_times[kMockPid] = std::numeric_limits<std::uint64_t>::max();
  ProcessHandleCache cache(std::make_unique<FakeOpener>(system));
  auto script = std::make_shared<Listings>(
      Listings{.listings = {{Listed(kMockPid, kSystemPid, L"mock.exe")}}, .reads = 0});
  const std::unique_ptr<ToolhelpProcessList> list = ScriptedToolhelp(script);
  for (int take = 0; take < 2; ++take) {
    const Result<RawProcesses> raw = list->Take(cache);
    ASSERT_TRUE(raw) << raw.error().ToString();
    ASSERT_EQ(raw->rows.size(), 1U) << "take " << take;
    EXPECT_EQ(raw->rows.front().key.create_time, std::numeric_limits<std::uint64_t>::max());
  }
  EXPECT_EQ(script->reads, 3U) << "the held handle needs no second listing";
}

TEST(ToolhelpListTest, TheSnapshotterKeysParentsAndColumnsFromTheOpens) {
  const std::shared_ptr<FakeSystem> system = ListedSystem();
  ProcessSnapshotter snapshotter(
      ScriptedToolhelp(ListedThenExited()),
      std::make_unique<UnavailableProcessorSource>(L"mock reason"),
      std::make_unique<FakeOpener>(system),
      [](std::span<const std::byte> /*sid*/) -> Result<std::wstring> {
        return std::wstring(L"MOCK\\user");
      },
      std::make_unique<UnavailableGuiResources>(), std::make_unique<NativeServiceList>());
  const ColumnSet user = ColumnSet().With(Column::kUser);
  const Result<std::shared_ptr<const ProcessSnapshot>> first =
      snapshotter.Take(user, std::stop_token());
  ASSERT_TRUE(first) << first.error().ToString();
  const ProcessSnapshot& snapshot = **first;
  ASSERT_EQ(snapshot.rows.size(), 3U);
  EXPECT_TRUE(std::ranges::is_sorted(snapshot.rows, {}, &ProcessRow::key));
  const ProcessRow* mock = snapshot.Find({.pid = kMockPid, .create_time = kFirstCreate});
  ASSERT_NE(mock, nullptr);
  EXPECT_EQ(mock->kind, RowKind::kProcess);
  const ProcessKey system_key{.pid = kSystemPid, .create_time = 0};
  EXPECT_EQ(mock->parent, system_key) << "System links its children whatever their create times";
  ASSERT_TRUE(mock->user && *mock->user);
  EXPECT_EQ((*mock->user)->sid, L"S-1-5-21-0-0-0-100");
  const ProcessRow* denied = snapshot.Find(system_key);
  ASSERT_NE(denied, nullptr);
  EXPECT_EQ(denied->kind, RowKind::kSystem);
  ASSERT_TRUE(denied->user);
  EXPECT_FALSE(*denied->user) << "the open is refused";
  // The handle of the process that exited after its open closes with the Retain.
  EXPECT_EQ(system->open_handles, 1U);

  ASSERT_TRUE(ValueOf(snapshotter.Take(user, std::stop_token())));
  EXPECT_EQ(system->open_handles, 1U);
  snapshotter.ReleaseHandles();
  EXPECT_EQ(system->open_handles, 0U);
}

[[nodiscard]] native::ProbeReport ReportWithTheProcessProbe(native::ProbeStatus status) {
  native::ProbeReport report;
  report.results.push_back(native::ProbeResult{
      .interface_name = std::wstring(native::kSystemProcessProbe),
      .status = status,
      .reason = status == native::ProbeStatus::kAvailable ? L"" : L"mock layout mismatch"});
  return report;
}

// The class 5 probe forced unavailable: Toolhelp32, recorded in the report and logged at INFO.
// Available: the class 5 list, nothing recorded. Not probed: Toolhelp32, and the probe's row added.
TEST(ToolhelpListTest, TheProbeReportChoosesTheList) {
  RecordingLogSink log;
  ProcessHandleCache cache(std::make_unique<NativeProcessOpener>());

  native::ProbeReport forced = ReportWithTheProcessProbe(native::ProbeStatus::kUnavailable);
  const std::unique_ptr<ProcessList> toolhelp = ChooseProcessList(forced, log);
  ASSERT_EQ(forced.results.size(), 1U);
  EXPECT_EQ(forced.results.front().reason, L"mock layout mismatch; process list from Toolhelp32");
  EXPECT_EQ(log.Count(L"INFO process list from Toolhelp32: the class 5 layout is unavailable: "
                      L"mock layout mismatch"),
            1U);
  const Result<RawProcesses> listed = toolhelp->Take(cache);
  ASSERT_TRUE(listed) << listed.error().ToString();
  EXPECT_EQ(listed->buffer_bytes, 0U) << "Toolhelp32 has no class 5 buffer";
  EXPECT_NE(RowOfPid(listed->rows, native::CurrentProcessId()), nullptr);

  native::ProbeReport available = ReportWithTheProcessProbe(native::ProbeStatus::kAvailable);
  const std::unique_ptr<ProcessList> nt = ChooseProcessList(available, log);
  EXPECT_TRUE(available.results.front().reason.empty());
  EXPECT_EQ(log.Count(L"Toolhelp32"), 1U);
  const Result<RawProcesses> queried = nt->Take(cache);
  ASSERT_TRUE(queried) << queried.error().ToString();
  EXPECT_GT(queried->buffer_bytes, 0U);

  native::ProbeReport unprobed;
  static_cast<void>(ChooseProcessList(unprobed, log));
  ASSERT_EQ(unprobed.results.size(), 1U);
  EXPECT_EQ(unprobed.results.front().interface_name, native::kSystemProcessProbe);
  EXPECT_EQ(unprobed.results.front().status, native::ProbeStatus::kUnavailable);
  EXPECT_EQ(unprobed.results.front().reason, L"not probed; process list from Toolhelp32");
  EXPECT_EQ(log.Count(L"Toolhelp32"), 2U);
}

}  // namespace
}  // namespace qi::snapshot
