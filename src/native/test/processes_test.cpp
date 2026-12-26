// The process and system queries of processes.h and devices.h against this process and system.

#include "qi/native/processes.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "process_info.h"
#include "qi/native/devices.h"
#include "qi/native/performance_clock.h"
#include "qi/native/process_command_line.h"
#include "qi/native/system_calls.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/test_support/suspended_child.h"

namespace qi::native {
namespace {

using test_support::HandleCountGuard;
using test_support::ValueOf;

constexpr std::optional<std::int64_t> kUnchanged = 0;

[[nodiscard]] const SystemProcessRecord* FindSelf(const SystemProcessList& list) {
  const auto self =
      std::ranges::find(list.records, GetCurrentProcessId(), &SystemProcessRecord::pid);
  return self == list.records.end() ? nullptr : &*self;
}

// A running program's file can be renamed and another file can take its name. The image path must
// name the file that runs, since the signature shown for the process is that file's.
TEST(ProcessesTest, TheImagePathFollowsARenameOfTheRunningFile) {
  const test_support::ScopedTempDir folder;
  const std::filesystem::path started = folder.path() / L"mockstarted.exe";
  const std::filesystem::path moved = folder.path() / L"mockmoved.exe";
  std::wstring system(MAX_PATH, L'\0');
  system.resize(GetSystemDirectoryW(system.data(), MAX_PATH));
  std::filesystem::copy_file(std::filesystem::path(system) / L"cmd.exe", started);
  const test_support::SuspendedChild child(L"\"" + started.wstring() + L"\" /d /k");
  ASSERT_TRUE(child.started());
  std::filesystem::rename(started, moved);
  std::filesystem::copy_file(moved, started);
  const Result<ProcessHandle> handle =
      ProcessHandle::Open(child.id(), ProcessAccess::kQueryLimited);
  ASSERT_TRUE(handle);
  const Result<std::wstring> path = handle->ImagePath();
  ASSERT_TRUE(path) << path.error().ToString();
  EXPECT_TRUE(EqualsIgnoringCase(*path, moved.wstring())) << *path;
}

// Longer than the first buffer, and than the 1,024 characters the kernel's process event keeps.
TEST(ProcessesTest, ALongCommandLineIsReadWhole) {
  const std::wstring command = L"cmd.exe /d /k rem " + std::wstring(3000, L'x');
  const test_support::SuspendedChild child(command);
  ASSERT_TRUE(child.started());
  const Result<ProcessHandle> handle =
      ProcessHandle::Open(child.id(), ProcessAccess::kQueryLimited);
  ASSERT_TRUE(handle);
  EXPECT_EQ(ValueOf(QueryCommandLine(*handle, DirectCalls())), command);
}

TEST(ProcessesTest, ThePerformanceClockPairsTheCounterWithTheSystemTime) {
  FILETIME before{};
  GetSystemTimePreciseAsFileTime(&before);
  const std::int64_t counter_before = PerformanceCounterNow();
  const PerformanceClock clock = QueryPerformanceClock();
  const std::int64_t counter_after = PerformanceCounterNow();
  FILETIME after{};
  GetSystemTimePreciseAsFileTime(&after);
  const auto ticks = [](const FILETIME& time) {
    constexpr unsigned kHighShift = 32;
    return (std::uint64_t{time.dwHighDateTime} << kHighShift) | time.dwLowDateTime;
  };
  EXPECT_GT(clock.frequency, 0);
  EXPECT_GE(clock.counter, counter_before);
  EXPECT_LE(clock.counter, counter_after);
  EXPECT_GE(clock.system_time, ticks(before));
  EXPECT_LE(clock.system_time, ticks(after));
}

TEST(ProcessesTest, TheProcessListHoldsThisProcess) {
  const Result<SystemProcessList> list = QuerySystemProcesses();
  const Result<ProcessTimes> times = ProcessHandle::Current().Times();
  const Result<std::wstring> image = ModuleFileName(nullptr);
  const Result<std::vector<ToolhelpProcess>> toolhelp = ToolhelpProcesses();
  ASSERT_TRUE(list && times && image && toolhelp);
  const SystemProcessRecord* self = FindSelf(*list);
  ASSERT_NE(self, nullptr);
  EXPECT_EQ(self->create_time, times->create);
  EXPECT_TRUE(EqualsIgnoringCase(self->name, FileNamePart(*image))) << self->name;
  const auto entry = std::ranges::find(*toolhelp, GetCurrentProcessId(), &ToolhelpProcess::pid);
  ASSERT_NE(entry, toolhelp->end());
  EXPECT_EQ(self->parent_pid, entry->parent_pid);
  EXPECT_GE(self->thread_count, 1U);
  EXPECT_LE(self->private_working_set, self->working_set);
}

TEST(ProcessesTest, TheBufferGrowsFromOneByte) {
  const Result<SystemProcessList> list = QuerySystemProcesses(1);
  ASSERT_TRUE(list);
  EXPECT_GT(list->buffer_bytes, 1U);
  EXPECT_NE(FindSelf(*list), nullptr);
}

TEST(ProcessesTest, ProcessorAndSystemCountersRead) {
  const Result<std::vector<ProcessorCounters>> processors = QueryProcessorCounters();
  ASSERT_TRUE(processors);
  ASSERT_FALSE(processors->empty());
  EXPECT_LE(processors->size(), LogicalProcessorCount());
  for (const ProcessorCounters& processor : *processors) {
    EXPECT_LE(processor.dpc + processor.interrupt, processor.kernel);
    EXPECT_LE(processor.idle, processor.kernel);
  }
  const Result<IoCounters> io = QuerySystemIo();
  ASSERT_TRUE(io);
  EXPECT_GT(io->read_operations + io->write_operations + io->other_operations, 0U);
  const Result<PerformanceCounters> memory = QueryPerformanceCounters();
  ASSERT_TRUE(memory);
  EXPECT_GT(memory->physical_total, memory->physical_available);
  EXPECT_GE(memory->commit_limit, memory->commit_total);
  const Result<SystemTimes> times = QuerySystemTimes();
  ASSERT_TRUE(times);
  EXPECT_LE(times->idle, times->kernel);
}

TEST(ProcessesTest, AProcessHandleReadsThisProcess) {
  static_cast<void>(ValueOf(ProcessHandle::Current().User()));  // Warm-up: LSA and SID caches.
  const HandleCountGuard guard;
  {
    const Result<ProcessHandle> handle =
        ProcessHandle::Open(GetCurrentProcessId(), ProcessAccess::kQueryLimited);
    ASSERT_TRUE(handle);
    const Result<ProcessTimes> opened = handle->Times();
    const Result<ProcessTimes> current = ProcessHandle::Current().Times();
    ASSERT_TRUE(opened && current);
    EXPECT_EQ(opened->create, current->create);
    const Result<std::wstring> path = handle->ImagePath();
    const Result<std::wstring> module = ModuleFileName(nullptr);
    ASSERT_TRUE(path && module);
    EXPECT_TRUE(EqualsIgnoringCase(*path, *module)) << *path;
    const Result<UserSid> user = handle->User();
    ASSERT_TRUE(user);
    EXPECT_TRUE(user->text.starts_with(L"S-1-")) << user->text;
    EXPECT_FALSE(user->binary.empty());
    EXPECT_GT(ValueOf(handle->HandleCount()).value_or(0), 0U);
    EXPECT_GT(ValueOf(handle->Memory()).value_or(ProcessMemory{}).working_set, 0U);
    EXPECT_TRUE(ValueOf(handle->Io()));
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(ProcessesTest, OpeningPidZeroFails) {
  const Result<ProcessHandle> idle = ProcessHandle::Open(0, ProcessAccess::kQueryLimited);
  ASSERT_FALSE(idle);
  EXPECT_EQ(idle.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_PARAMETER));
}

TEST(ProcessesTest, ThisUsersSidHasAnAccountName) {
  const Result<UserSid> user = ProcessHandle::Current().User();
  ASSERT_TRUE(user);
  const Result<std::wstring> name = AccountNameOfSid(user->binary);
  ASSERT_TRUE(name);
  EXPECT_FALSE(name->empty());
  EXPECT_FALSE(AccountNameOfSid({}));
  // A header claiming five sub-authorities in two bytes, and the SID one byte short or long.
  const std::array<std::byte, 2> header_only = {std::byte{1}, std::byte{5}};
  const Result<std::wstring> short_header = AccountNameOfSid(header_only);
  ASSERT_FALSE(short_header);
  EXPECT_EQ(short_header.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_SID));
  const std::span<const std::byte> whole(user->binary);
  EXPECT_FALSE(AccountNameOfSid(whole.first(whole.size() - 1)));
  std::vector<std::byte> longer(user->binary);
  longer.push_back(std::byte{0});
  EXPECT_FALSE(AccountNameOfSid(longer));
}

TEST(ProcessesTest, TheWindowsDriveHasADevice) {
  const Result<std::wstring> windows = WindowsDirectory();
  ASSERT_TRUE(windows);
  ASSERT_FALSE(windows->empty());
  const std::vector<DriveDevice> drives = QueryDriveDevices();
  const auto drive = std::ranges::find(drives, windows->front(), &DriveDevice::letter);
  ASSERT_NE(drive, drives.end());
  EXPECT_TRUE(drive->target.starts_with(L"\\Device\\")) << drive->target;
  EXPECT_TRUE(ValueOf(CurrentUserSidText()).value_or(L"").starts_with(L"S-1-"));
}

}  // namespace
}  // namespace qi::native
