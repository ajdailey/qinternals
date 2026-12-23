// The Merger's registry, process, module and network joins.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "merge_rig.h"
#include "qi/capture/event.h"
#include "qi/capture/known_process.h"
#include "qi/capture/open_objects.h"

namespace qi::capture {
namespace {

using test::KernelProcess;
using test::kNotFound;
using test::kPid;
using test::kStep;
using test::kT;
using test::kUserAddress;
using test::kWindow;
using test::Make;
using test::MergeRig;
using test::ProcessStart;
using test::ProcessStop;
using test::Rec;
using test::RegistryOp;
using test::Row;

constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'1000;
constexpr std::uint64_t kBlock = 0xFFFF'B000'0000'2000;
constexpr std::uint32_t kChild = 5000;
constexpr std::uint64_t kCreateTime = 133'000'000'000'000'000;
constexpr const wchar_t* kMachine = L"\\REGISTRY\\MACHINE\\MOCK";
constexpr const wchar_t* kImage = L"\\Device\\Mock\\mock.exe";

// An open of `relative` under the control block of the rig, or of none.
[[nodiscard]] Rec OpenKey(std::int64_t time, std::wstring relative,
                          const test::OpenedKey& key = {.object = kKeyObject}) {
  Rec made = RegistryOp(Operation::kRegOpenKey, time, key);
  made.record.key = kBlock;
  made.name = std::move(relative);
  return made;
}

[[nodiscard]] Rec Block(Operation operation, std::int64_t time, std::wstring name) {
  Rec made = Make(operation, Source::kKernelRegistry, time);
  made.record.object = kBlock;
  made.name = std::move(name);
  return made;
}

[[nodiscard]] Rec SetValue(std::int64_t time, std::uint64_t object, std::wstring value) {
  Rec made = RegistryOp(Operation::kRegSetValue, time, {.object = object});
  made.detail = std::move(value);
  return made;
}

// The rows of `recs` arriving as given and in reverse, which must agree.
[[nodiscard]] std::vector<Row> BothOrders(std::vector<Rec> recs) {
  MergeRig forward;
  forward.AddAll(recs);
  std::vector<Row> rows = forward.Finish();
  std::ranges::reverse(recs);
  MergeRig backward;
  backward.AddAll(recs);
  const std::vector<Row> reversed = backward.Finish();
  EXPECT_EQ(rows.size(), reversed.size());
  for (std::size_t i = 0; i < std::min(rows.size(), reversed.size()); ++i) {
    EXPECT_EQ(rows.at(i).event.kind, reversed.at(i).event.kind) << i;
    EXPECT_EQ(rows.at(i).path, reversed.at(i).path) << i;
    EXPECT_EQ(rows.at(i).event.flags, reversed.at(i).event.flags) << i;
    EXPECT_EQ(rows.at(i).process.create_time, reversed.at(i).process.create_time) << i;
    EXPECT_EQ(rows.at(i).command_line, reversed.at(i).command_line) << i;
  }
  return rows;
}

TEST(MergeRegistryTest, ARelativeOpenJoinsItsBaseAndNamesItsKeyObject) {
  const std::vector<Row> rows =
      BothOrders({Block(Operation::kKcbName, 990, kMachine), OpenKey(1000, L"Sub"),
                  SetValue(1001, kKeyObject, L"Value")});
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).path, std::wstring(kMachine) + L"\\Sub");
  EXPECT_EQ(rows.at(1).path, std::wstring(kMachine) + L"\\Sub\\Value");
  EXPECT_EQ(rows.at(1).event.kind, EventKind::kRegSetValue);
}

TEST(MergeRegistryTest, AWholeNameIgnoresTheBase) {
  const std::vector<Row> rows = BothOrders(
      {Block(Operation::kKcbName, 990, kMachine), OpenKey(1000, L"\\Registry\\User\\Mock")});
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).path, L"\\Registry\\User\\Mock");
}

TEST(MergeRegistryTest, AReusedKeyObjectOrControlBlockNeverKeepsItsOldName) {
  const std::vector<Row> rows =
      BothOrders({Block(Operation::kKcbName, 990, kMachine), OpenKey(1000, L"Sub"),
                  RegistryOp(Operation::kRegCloseKey, 1002, {.object = kKeyObject}),
                  SetValue(1003, kKeyObject, L"V"),
                  Block(Operation::kKcbNameDelete, 1004, kMachine), OpenKey(1005, L"Other")});
  ASSERT_EQ(rows.size(), 4U);
  EXPECT_EQ(rows.at(1).path, std::wstring(kMachine) + L"\\Sub") << "the close itself";
  EXPECT_FALSE(rows.at(1).Has(event_flag::kPartialPath));
  EXPECT_EQ(rows.at(2).path, L"V") << "the key object after its close";
  EXPECT_TRUE(rows.at(2).Has(event_flag::kPartialPath));
  EXPECT_EQ(rows.at(3).path, L"Other") << "the control block after its delete";
  EXPECT_TRUE(rows.at(3).Has(event_flag::kPartialPath));
}

TEST(MergeRegistryTest, AFailedOpenNamesNothing) {
  const std::vector<Row> rows =
      BothOrders({OpenKey(1000, kMachine, {.object = kKeyObject, .status = kNotFound}),
                  SetValue(1001, kKeyObject, L"V")});
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).event.status, kNotFound);
  EXPECT_EQ(rows.at(1).path, L"V");
  EXPECT_TRUE(rows.at(1).Has(event_flag::kPartialPath));
}

// An open under a key without a name gives the end of a name, and so does every row of the key it
// opened, until a record names the key whole.
TEST(MergeRegistryTest, APartialPathStaysMarkedOnEveryRowOfItsKey) {
  constexpr std::int64_t kWhole = 1004;
  Rec whole = Block(Operation::kKcbName, kWhole, kMachine);
  whole.record.object = kKeyObject;
  const std::vector<Row> rows =
      BothOrders({OpenKey(1000, L"Software\\Mock"), SetValue(1002, kKeyObject, L"V"), whole,
                  SetValue(1005, kKeyObject, L"V"), OpenKey(1006, L"\\REGISTRYX"),
                  RegistryOp(Operation::kRegQueryKey, 1007, {.object = kBlock})});
  ASSERT_EQ(rows.size(), 5U);
  EXPECT_EQ(rows.at(0).path, L"Software\\Mock");
  EXPECT_TRUE(rows.at(0).Has(event_flag::kPartialPath));
  EXPECT_EQ(rows.at(1).path, L"Software\\Mock\\V");
  EXPECT_TRUE(rows.at(1).Has(event_flag::kPartialPath));
  EXPECT_EQ(rows.at(2).path, std::wstring(kMachine) + L"\\V");
  EXPECT_FALSE(rows.at(2).Has(event_flag::kPartialPath));
  EXPECT_TRUE(rows.at(3).Has(event_flag::kPartialPath)) << "not below \\REGISTRY";
  EXPECT_EQ(rows.at(4).path, L"");
  EXPECT_FALSE(rows.at(4).Has(event_flag::kPartialPath)) << "no name at all";
}

TEST(MergeRegistryTest, AKeyOpenBeforeTheStartIsNamed) {
  OpenObjects open;
  open.keys.push_back({.object = kKeyObject, .name = kMachine});
  MergeRig rig(test::MillisecondOptions(), open);
  rig.Add(SetValue(kT, kKeyObject, L"V"));
  EXPECT_EQ(rig.Finish().at(0).path, std::wstring(kMachine) + L"\\V");
}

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

// What a read of the process's command line gives, and whether the row takes it.
struct CutCase {
  const char* name = "";
  std::int64_t kernel_time = kT + 1;
  wchar_t text = L'x';
  std::uint64_t create_time = kCreateTime;
  bool read = true;
  bool taken = false;
};

TEST(MergeProcessTest, ACutCommandLineIsReadFromTheProcessItIsOf) {
  constexpr std::size_t kCut = 1023;
  const std::wstring cut(kCut, L'x');
  for (const CutCase& with :
       {CutCase{.name = "after the start", .taken = true},
        CutCase{.name = "before the start", .kernel_time = kT - 1, .taken = true},
        CutCase{.name = "another text", .text = L'y'},
        CutCase{.name = "a later process of the PID", .create_time = kCreateTime + 1},
        CutCase{.name = "stored before its read", .read = false}}) {
    SCOPED_TRACE(with.name);
    detail::MergeOptions options = test::MillisecondOptions();
    int reads = 0;
    options.read_command_line = [&](std::uint32_t pid) -> std::optional<RunningCommandLine> {
      EXPECT_EQ(pid, kChild);
      ++reads;
      return RunningCommandLine{.create_time = with.create_time,
                                .text = std::wstring(kCut, with.text) + L" tail"};
    };
    MergeRig rig(options);
    rig.AddAll({ProcessStart(kT, {.pid = kChild, .create_time = kCreateTime}, kImage),
                KernelProcess(Operation::kKernelProcessStart, with.kernel_time, {.pid = kChild},
                              L"mock.exe", cut),
                KernelProcess(Operation::kKernelProcessStart, kT + 2, {.pid = kChild + 4}, L"b.exe",
                              L"short")});
    EXPECT_EQ(reads, 0) << "a read waits for ReadCommandLines";
    if (with.read) {
      EXPECT_FALSE(rig.merger().ReadCommandLines(1));
    }
    const std::vector<Row> rows = rig.Finish();
    EXPECT_FALSE(rig.merger().ReadCommandLines(1));
    EXPECT_EQ(reads, with.read ? 1 : 0);
    EXPECT_EQ(rows.at(1).command_line, with.taken ? cut + L" tail" : cut);
  }
}

// The listed process of a rundown record is the one whose create time the read must have.
TEST(MergeProcessTest, ARunningProcessTakesItsWholeCommandLine) {
  constexpr std::size_t kCut = 1023;
  const std::wstring cut(kCut, L'x');
  OpenObjects open;
  open.processes.push_back(
      {.key = {.pid = kPid, .create_time = kCreateTime}, .parent_pid = 4, .name = L"mock.exe"});
  for (const bool same : {true, false}) {
    detail::MergeOptions options = test::MillisecondOptions();
    options.read_command_line = [&](std::uint32_t /*pid*/) -> std::optional<RunningCommandLine> {
      return RunningCommandLine{.create_time = kCreateTime + (same ? 0U : 1U),
                                .text = cut + L" tail"};
    };
    MergeRig rig(options, open);
    rig.AddAll(
        {KernelProcess(Operation::kKernelProcessRundown, kT, {.pid = kPid}, L"mock.exe", cut),
         Make(Operation::kThreadStart, Source::kProcess, kT + 1)});
    EXPECT_FALSE(rig.merger().ReadCommandLines(1));
    EXPECT_EQ(rig.Finish().at(0).command_line, same ? cut + L" tail" : cut);
  }
}

[[nodiscard]] Rec Image(Operation operation, std::uint64_t base, std::wstring path,
                        std::int64_t time) {
  constexpr std::uint64_t kImageBytes = 0x10000;
  Rec made = Make(operation, Source::kProcess, time);
  made.record.key = base;
  made.record.value = kImageBytes;
  made.name = std::move(path);
  return made;
}

TEST(MergeProcessTest, AStacksFramesNameTheModulesLoadedAtItsTime) {
  constexpr std::uint64_t kDriver = 0xFFFF'F800'0000'0000;
  constexpr std::uint64_t kUnmapped = kUserAddress + 0x20000;
  Rec key = RegistryOp(Operation::kRegQueryKey, kT + 2, {.object = kKeyObject});
  key.stack = {kDriver + 1, kUserAddress, kUnmapped};
  Rec later = key;
  later.record.time = kT + kStep + 2;
  Rec driver = Image(Operation::kImageLoad, kDriver, L"mock.sys", kT);
  driver.record.pid = 4;
  const std::vector<Row> rows =
      BothOrders({driver, Image(Operation::kImageLoad, kUserAddress - 0x1000, L"a.dll", kT + 1),
                  key, Image(Operation::kImageUnload, kUserAddress - 0x1000, L"", kT + kStep),
                  Image(Operation::kImageLoad, kUserAddress, L"b.dll", kT + kStep + 1), later});
  ASSERT_EQ(rows.size(), 6U);
  EXPECT_EQ(rows.at(2).stack, key.stack);
  EXPECT_EQ(rows.at(2).modules, (std::vector<std::wstring>{L"mock.sys", L"a.dll", L""}));
  EXPECT_EQ(rows.at(3).path, L"a.dll") << "an unload has the loaded path";
  EXPECT_EQ(rows.at(5).modules, (std::vector<std::wstring>{L"mock.sys", L"b.dll", L""}));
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

TEST(MergeNetworkTest, ARowHasBothEndpointsAndTheSize) {
  constexpr std::uint32_t kPorts = (50312U << 16U) | 443U;
  constexpr std::uint32_t kBytes = 40;
  Rec send = Make(Operation::kTcpSend, Source::kNetwork, kT);
  send.record.size = kBytes;
  send.record.info = kPorts;
  send.record.flags = record_flag::kAnsiName;  // The rig's narrow form: one byte per character.
  send.name = std::wstring{L'\x7F', L'\0', L'\0', L'\x01'};
  send.detail = std::wstring{L'\x02C0', L'\x0A00'};  // C0 02 00 0A, as UTF-16 units.
  const std::vector<Row> rows = BothOrders({send});
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).event.kind, EventKind::kTcpSend);
  EXPECT_EQ(rows.at(0).path, L"127.0.0.1:50312 -> 192.2.0.10:443");
  EXPECT_EQ(rows.at(0).event.size, kBytes);
}

}  // namespace
}  // namespace qi::capture
