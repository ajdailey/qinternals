// HandleSnapshotter: the table and process list joined on this system and through fakes.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "fake_sources.h"
#include "qi/native/handles.h"
#include "qi/native/processes.h"
#include "qi/native/text.h"
#include "qi/snapshot/handle_snapshotter.h"
#include "qi/test_support/handle_count_guard.h"

namespace qi::snapshot {
namespace {

using test_support::HandleCountGuard;

constexpr std::optional<std::int64_t> kUnchanged = 0;
constexpr std::uint64_t kMockHandle = 0x44;

class FakeHandleTable final : public HandleTable {
 public:
  explicit FakeHandleTable(std::vector<native::SystemHandle> handles)
      : handles_(std::move(handles)) {}
  [[nodiscard]] Result<native::SystemHandleList> Read() override {
    return native::SystemHandleList{.handles = handles_, .buffer_bytes = 1};
  }

 private:
  std::vector<native::SystemHandle> handles_;
};

[[nodiscard]] ProcessRow Row(std::uint32_t pid, std::uint64_t create_time, std::wstring name) {
  ProcessRow row;
  row.key = ProcessKey{.pid = pid, .create_time = create_time};
  row.name = std::move(name);
  return row;
}

[[nodiscard]] HandleSnapshotter FakeSnapshotter(std::vector<native::SystemHandle> handles,
                                                std::vector<ProcessRow> rows) {
  return {std::make_unique<FakeHandleTable>(std::move(handles)),
          std::make_unique<ListedProcesses>(std::move(rows)),
          std::make_unique<FakeOpener>(std::make_shared<FakeSystem>())};
}

// The table outgrows a one-byte first buffer, and this process's handle carries its key and name.
TEST(HandleSnapshotTest, ThisProcessesHandleCarriesItsKeyAndName) {
  const HandleCountGuard guard;
  {
    const wil::unique_handle event(CreateEventExW(nullptr, nullptr, 0, SYNCHRONIZE));
    ASSERT_TRUE(event);
    const Result<native::ProcessTimes> times = native::ProcessHandle::Current().Times();
    ASSERT_TRUE(times);
    HandleSnapshotter snapshotter(std::make_unique<NtHandleTable>(1),
                                  std::make_unique<NtProcessList>(),
                                  std::make_unique<NativeProcessOpener>());
    const Result<std::shared_ptr<const HandleSnapshot>> snapshot =
        snapshotter.Take(std::stop_token());
    ASSERT_TRUE(snapshot) << snapshot.error().ToString();
    EXPECT_GT((*snapshot)->buffer_bytes, 1U);
    const auto value = std::bit_cast<std::uintptr_t>(event.get());
    const auto row = std::ranges::find_if((*snapshot)->rows, [value](const HandleRow& candidate) {
      return candidate.process.pid == GetCurrentProcessId() && candidate.handle == value;
    });
    ASSERT_NE(row, (*snapshot)->rows.end());
    EXPECT_EQ(row->process.create_time, times->create);
    EXPECT_EQ(row->access, static_cast<std::uint32_t>(SYNCHRONIZE));
    const HandleProcess* self = FindHandleProcess(**snapshot, GetCurrentProcessId());
    ASSERT_NE(self, nullptr);
    EXPECT_TRUE(native::EqualsIgnoringCase(self->name, L"qi_snapshot_test.exe")) << self->name;
    EXPECT_TRUE(std::ranges::is_sorted((*snapshot)->rows, [](const HandleRow& a,
                                                             const HandleRow& b) {
      return a.process.pid != b.process.pid ? a.process.pid < b.process.pid : a.handle < b.handle;
    }));
    snapshotter.ReleaseHandles();
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

// A row of a PID the process list lacks has create time 0; a PID listed twice keeps the newest.
TEST(HandleSnapshotTest, RowsTakeTheNewestProcessOfTheirPid) {
  HandleSnapshotter snapshotter = FakeSnapshotter(
      {{.pid = kOtherPid,
        .value = kMockHandle,
        .object = 0,
        .granted_access = 1,
        .type_index = 2,
        .attributes = 0},
       {.pid = kMockPid,
        .value = kMockHandle,
        .object = 0,
        .granted_access = 1,
        .type_index = 2,
        .attributes = 0}},
      {Row(kMockPid, kFirstCreate, L"old.exe"), Row(kMockPid, kSecondCreate, L"new.exe")});
  const Result<std::shared_ptr<const HandleSnapshot>> snapshot =
      snapshotter.Take(std::stop_token());
  ASSERT_TRUE(snapshot);
  ASSERT_EQ((*snapshot)->rows.size(), 2U);
  EXPECT_EQ((*snapshot)->rows.at(0).process,
            (ProcessKey{.pid = kMockPid, .create_time = kSecondCreate}));
  EXPECT_TRUE((*snapshot)->rows.at(0).listed);
  EXPECT_EQ((*snapshot)->rows.at(1).process, (ProcessKey{.pid = kOtherPid, .create_time = 0}));
  EXPECT_FALSE((*snapshot)->rows.at(1).listed);
  ASSERT_EQ((*snapshot)->processes.size(), 1U);
  EXPECT_EQ((*snapshot)->processes.front().name, L"new.exe");
  EXPECT_EQ(FindHandleProcess(**snapshot, kOtherPid), nullptr);
}

// A process list whose one process is created while it is read, `ahead` later than then.
class StartingProcess final : public ProcessList {
 public:
  explicit StartingProcess(std::uint64_t ahead) : ahead_(ahead) {}
  [[nodiscard]] Result<RawProcesses> Take(ProcessHandleCache& /*handles*/) override {
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    constexpr unsigned kHighShift = 32;
    const std::uint64_t created =
        ((std::uint64_t{now.dwHighDateTime} << kHighShift) | now.dwLowDateTime) + ahead_;
    return RawProcesses{.rows = {Row(kMockPid, created, L"new.exe")},
                        .system_times = {},
                        .taken = {},
                        .buffer_bytes = 0};
  }

 private:
  std::uint64_t ahead_;
};

// The handles of a PID that a process created since the table read has are not that process's. A
// create time still to come is of a clock set back, and the handles stay the process's.
TEST(HandleSnapshotTest, AProcessCreatedDuringTheReadsHasNoneOfTheRows) {
  constexpr std::uint64_t kOneDay = 864'000'000'000;
  for (const std::uint64_t ahead : {std::uint64_t{0}, kOneDay}) {
    HandleSnapshotter snapshotter(
        std::make_unique<FakeHandleTable>(std::vector<native::SystemHandle>{{.pid = kMockPid,
                                                                             .value = kMockHandle,
                                                                             .object = 0,
                                                                             .granted_access = 1,
                                                                             .type_index = 2,
                                                                             .attributes = 0}}),
        std::make_unique<StartingProcess>(ahead),
        std::make_unique<FakeOpener>(std::make_shared<FakeSystem>()));
    const Result<std::shared_ptr<const HandleSnapshot>> snapshot =
        snapshotter.Take(std::stop_token());
    ASSERT_TRUE(snapshot);
    ASSERT_EQ((*snapshot)->rows.size(), 1U);
    EXPECT_EQ((*snapshot)->rows.front().listed, ahead != 0);
    EXPECT_EQ((*snapshot)->rows.front().process.create_time == 0, ahead == 0);
  }
}

TEST(HandleSnapshotTest, AStopRequestCancelsAndAnUnavailableTableFails) {
  HandleSnapshotter snapshotter = FakeSnapshotter({}, {});
  std::stop_source stop;
  stop.request_stop();
  const Result<std::shared_ptr<const HandleSnapshot>> canceled = snapshotter.Take(stop.get_token());
  ASSERT_FALSE(canceled);
  EXPECT_EQ(canceled.error().code(), kErrorCancelled);

  native::ProbeReport report;
  report.results.push_back(
      native::ProbeResult{.interface_name = std::wstring(native::kHandleTableProbe),
                          .status = native::ProbeStatus::kUnavailable,
                          .reason = L"mock reason"});
  const std::unique_ptr<HandleTable> table = ChooseHandleTable(report);
  const Result<native::SystemHandleList> read = table->Read();
  ASSERT_FALSE(read);
  EXPECT_EQ(read.error().code(), kErrorNotSupported);
  EXPECT_EQ(read.error().operation(),
            L"handle table: unavailable on this Windows build: mock reason");
  report.results.front().status = native::ProbeStatus::kAvailable;
  EXPECT_NE(dynamic_cast<NtHandleTable*>(ChooseHandleTable(report).get()), nullptr);
}

}  // namespace
}  // namespace qi::snapshot
