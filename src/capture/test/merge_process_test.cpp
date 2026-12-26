// The Merger's process joins.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "merge_rig.h"
#include "qi/capture/event.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"

namespace qi::capture {
namespace {

using test::BothOrders;
using test::KernelProcess;
using test::kPid;
using test::kT;
using test::kWindow;
using test::Make;
using test::MergeRig;
using test::ProcessStart;
using test::ProcessStop;
using test::Rec;
using test::Row;

constexpr std::uint32_t kChild = 5000;
constexpr std::uint64_t kCreateTime = 133'000'000'000'000'000;
constexpr const wchar_t* kImage = L"\\Device\\Mock\\mock.exe";

TEST(MergeProcessTest, AStartHasTheParentsRowAndItsOwnWithTheKernelsCommandLine) {
  for (const std::int64_t kernel_time : {999, 1002}) {
    const std::vector<Row> rows =
        BothOrders({ProcessStart(1000, {.pid = kChild, .create_time = kCreateTime}, kImage),
                    KernelProcess(Operation::kKernelProcessStart, kernel_time, {.pid = kChild},
                                  L"mock.exe", L"mock.exe --flagword")});
    ASSERT_EQ(rows.size(), 2U) << kernel_time;
    EXPECT_EQ(rows.at(0).event.kind, EventKind::kProcessCreate);
    EXPECT_EQ(rows.at(0).process.pid, kPid);
    EXPECT_EQ(rows.at(0).event.value, kChild);
    EXPECT_EQ(rows.at(0).detail, L"mock.exe --flagword");
    EXPECT_EQ(rows.at(1).event.kind, EventKind::kProcessStart);
    EXPECT_EQ(rows.at(1).process.pid, kChild);
    EXPECT_EQ(rows.at(1).process.create_time, kCreateTime);
    EXPECT_EQ(rows.at(1).process.parent_pid, kPid);
    EXPECT_EQ(rows.at(1).image, kImage);
    EXPECT_EQ(rows.at(1).command_line, L"mock.exe --flagword");
  }
}

TEST(MergeProcessTest, AReusedPidIsAnotherProcess) {
  const std::vector<Row> rows = BothOrders(
      {ProcessStart(1000, {.pid = kChild, .create_time = kCreateTime},
                    L"\\Device\\Mock\\first.exe"),
       KernelProcess(Operation::kKernelProcessStart, 1001, {.pid = kChild}, L"first.exe", L"first"),
       ProcessStop(1010, {.pid = kChild}),
       ProcessStart(1020, {.pid = kChild, .create_time = kCreateTime + 1}, kImage),
       KernelProcess(Operation::kKernelProcessStart, 1021, {.pid = kChild}, L"mock.exe", L"second"),
       ProcessStop(1030, {.pid = kChild})});
  ASSERT_EQ(rows.size(), 6U);
  EXPECT_EQ(rows.at(2).event.kind, EventKind::kProcessExit);
  EXPECT_EQ(rows.at(2).image, L"\\Device\\Mock\\first.exe");
  EXPECT_EQ(rows.at(2).command_line, L"first");
  EXPECT_EQ(rows.at(5).image, kImage);
  EXPECT_EQ(rows.at(5).command_line, L"second");
  EXPECT_EQ(rows.at(5).process.create_time, kCreateTime + 1);
}

// The first process's exit was lost with others: its PID's next start still is another process.
TEST(MergeProcessTest, AStartEndsTheProcessThatHadItsPid) {
  OpenObjects open;
  open.processes.push_back(
      {.key = {.pid = kChild, .create_time = kCreateTime}, .parent_pid = 4, .name = L"first.exe"});
  MergeRig rig(test::MillisecondOptions(), open);
  Rec thread = Make(Operation::kThreadStart, Source::kProcess, kT - 1);
  thread.record.pid = kChild;
  rig.AddAll({thread, ProcessStart(kT, {.pid = kChild, .create_time = kCreateTime + 1}, kImage)});
  thread.record.time = kT + 1;
  rig.Add(thread);
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 4U);
  EXPECT_EQ(rows.at(0).image, L"first.exe");
  EXPECT_EQ(rows.at(0).process.create_time, kCreateTime);
  EXPECT_EQ(rows.at(3).image, kImage);
  EXPECT_EQ(rows.at(3).process.create_time, kCreateTime + 1);
}

TEST(MergeProcessTest, ALateRecordGoesToTheProcessThatRanAtItsTime) {
  MergeRig rig;
  rig.AddAll(
      {ProcessStart(kT, {.pid = kChild, .create_time = kCreateTime}, L"\\Device\\Mock\\first.exe"),
       ProcessStop(kT + 2, {.pid = kChild}),
       ProcessStart(kT + 3, {.pid = kChild, .create_time = kCreateTime + 1}, kImage)});
  rig.merger().Advance(kT + 3 + kWindow);
  Rec thread = Make(Operation::kThreadStart, Source::kProcess, kT + 1);
  thread.record.pid = kChild;
  rig.Add(thread);
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 6U);
  EXPECT_EQ(rows.at(5).image, L"\\Device\\Mock\\first.exe");
}

TEST(MergeProcessTest, TheRundownGivesARunningProcessItsCommandLine) {
  OpenObjects open;
  open.processes.push_back(
      {.key = {.pid = kPid, .create_time = kCreateTime}, .parent_pid = 4, .name = L"Mock.exe"});
  MergeRig rig(test::MillisecondOptions(), open);
  const Rec thread = Make(Operation::kThreadStart, Source::kProcess, 1001);
  rig.AddAll(
      {KernelProcess(Operation::kKernelProcessRundown, kT, {.pid = kPid}, L"mock.exe", L"mock -x"),
       thread});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).command_line, L"mock -x");
  EXPECT_EQ(rows.at(0).process.create_time, kCreateTime);

  // The listed process exited before the sessions started and another has its PID.
  MergeRig other(test::MillisecondOptions(), open);
  other.AddAll(
      {KernelProcess(Operation::kKernelProcessRundown, kT, {.pid = kPid}, L"new.exe", L"new"),
       thread});
  EXPECT_EQ(other.Finish().at(0).image, L"new.exe");
  EXPECT_EQ(other.Rows().at(0).process.create_time, 0U);
}

// The record of a process whose image name has bytes above ASCII, in a code page it does not name.
TEST(MergeProcessTest, ANameOutsideAsciiKeepsTheListedProcess) {
  const std::wstring listed = L"\x0442\x0435\x0441\x0442.exe";
  OpenObjects open;
  open.processes.push_back(
      {.key = {.pid = kPid, .create_time = kCreateTime}, .parent_pid = 4, .name = listed});
  MergeRig rig(test::MillisecondOptions(), open);
  rig.AddAll({KernelProcess(Operation::kKernelProcessRundown, kT, {.pid = kPid},
                            L"\x00F2\x00E5\x00F1\x00F2.exe", L"mock -x"),
              Make(Operation::kThreadStart, Source::kProcess, kT + 1)});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).image, listed);
  EXPECT_EQ(rows.at(0).process.create_time, kCreateTime);
  EXPECT_EQ(rows.at(0).command_line, L"mock -x");
}

// After a gap, a PID whose process had ended may be a process whose start was lost.
TEST(MergeProcessTest, AnEndedProcessTakesNoRecordPastAGap) {
  MergeRig rig;
  Rec thread = Make(Operation::kThreadStop, Source::kProcess, kT + 2);
  thread.record.pid = kChild;
  rig.AddAll({ProcessStart(kT, {.pid = kChild, .create_time = kCreateTime}, kImage),
              ProcessStop(kT + 1, {.pid = kChild}), thread});
  thread.record.time = kT + 3;
  rig.Add(thread, 3);
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 6U);
  EXPECT_EQ(rows.at(3).image, kImage);
  EXPECT_EQ(rows.at(5).image, L"");
  EXPECT_EQ(rows.at(5).process.pid, kChild);
}

// The manifest session's exit was lost: the kernel session's record of it ends the process.
TEST(MergeProcessTest, TheKernelSessionsExitEndsAProcessForTheGapRule) {
  MergeRig rig;
  Rec exit = Make(Operation::kKernelProcessEnd, Source::kKernelProcess, kT + 1);
  exit.record.pid = kChild;
  Rec thread = Make(Operation::kThreadStart, Source::kProcess, kT + 3);
  thread.record.pid = kChild;
  rig.AddAll({ProcessStart(kT, {.pid = kChild, .create_time = kCreateTime}, kImage), exit});
  rig.Add(thread, 3);
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 4U);
  EXPECT_EQ(rows.at(3).event.kind, EventKind::kThreadCreate);
  EXPECT_EQ(rows.at(3).image, L"");
  EXPECT_EQ(rows.at(3).process.create_time, 0U);
}

}  // namespace
}  // namespace qi::capture
