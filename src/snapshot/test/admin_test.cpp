// Elevated: every process Toolhelp32 lists is in the process list taken at the same time, with
// the same parent PID and, where this token can open it, the same create time.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <utility>
#include <vector>

#include "qi/native/processes.h"
#include "qi/native/scoped_privilege.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/process_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/test_support/result_value.h"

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

}  // namespace
}  // namespace qi::snapshot
