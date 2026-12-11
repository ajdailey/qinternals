// Native-access lane: the suspended state QuerySystemProcesses reads from this build's thread
// records, of a child created suspended and then resumed. Its thread state and wait reason are
// values no Windows header declares.

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <thread>

#include "qi/native/processes.h"
#include "qi/test_support/suspended_child.h"

namespace qi::native {
namespace {

constexpr std::chrono::milliseconds kBound{2000};
constexpr std::chrono::milliseconds kPoll{10};

// The suspended state of process `pid` once it is `expected`, else as it was at the bound: a new
// thread runs up to its suspension, and a resumed one is scheduled again, after the call returns.
[[nodiscard]] std::optional<bool> SuspendedReads(std::uint32_t pid, bool expected) {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  for (;;) {
    const Result<SystemProcessList> list = QuerySystemProcesses();
    if (!list) {
      ADD_FAILURE() << list.error().ToString();
      return std::nullopt;
    }
    const auto record = std::ranges::find(list->records, pid, &SystemProcessRecord::pid);
    if (record == list->records.end()) {
      ADD_FAILURE() << "process " << pid << " is not listed";
      return std::nullopt;
    }
    if (record->suspended == expected || std::chrono::steady_clock::now() >= deadline) {
      return record->suspended;
    }
    std::this_thread::sleep_for(kPoll);
  }
}

TEST(SuspendedProcessTest, AChildReadsSuspendedUntilItIsResumed) {
  const test_support::SuspendedChild child;
  ASSERT_TRUE(child.started()) << GetLastError();
  EXPECT_EQ(SuspendedReads(child.id(), true), true);
  ASSERT_TRUE(child.Resume()) << GetLastError();
  EXPECT_EQ(SuspendedReads(child.id(), false), false);
  // This process runs the query, so one thread at least is not suspended.
  EXPECT_EQ(SuspendedReads(GetCurrentProcessId(), false), false);
}

// Every process's thread records fit its entry and name that process: none reads unknown.
TEST(SuspendedProcessTest, EveryProcessHasAState) {
  const Result<SystemProcessList> list = QuerySystemProcesses();
  ASSERT_TRUE(list) << list.error().ToString();
  for (const SystemProcessRecord& record : list->records) {
    EXPECT_TRUE(record.suspended) << record.pid << ' ' << testing::PrintToString(record.name);
  }
}

}  // namespace
}  // namespace qi::native
