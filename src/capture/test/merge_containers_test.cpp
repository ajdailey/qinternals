// The names of keys that a process in a Windows container opened.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "merge_rig.h"
#include "qi/capture/event.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"
#include "registry_records.h"

namespace qi::capture {
namespace {

using test::BothOrders;
using test::kPid;
using test::kStep;
using test::kT;
using test::kWindow;
using test::Make;
using test::MergeRig;
using test::ProcessStart;
using test::ProcessStop;
using test::Rec;
using test::RegistryOp;
using test::Row;

constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'1000;
constexpr std::uint64_t kBelow = 0xFFFF'B000'0000'2000;
constexpr std::uint64_t kHostKey = 0xFFFF'B000'0000'3000;
constexpr std::uint64_t kServed = 0xFFFF'B000'0000'4000;
constexpr std::uint64_t kBlock = 0xFFFF'C000'0000'1000;
constexpr std::int64_t kLater = kT + 4;
constexpr std::uint32_t kChild = 5000;
constexpr std::uint32_t kGrandchild = 6000;
constexpr const wchar_t* kMachine = L"\\REGISTRY\\MACHINE\\MOCK";
constexpr const wchar_t* kCopy = L"\\REGISTRY\\WC\\MOCK";
constexpr const wchar_t* kImage = L"\\Device\\Mock\\mock.exe";

struct Names {
  std::uint64_t object = kKeyObject;
  std::uint64_t base = 0;
  std::wstring name = kMachine;
};

[[nodiscard]] Rec Open(std::int64_t time, Names names = {}) {
  Rec made = RegistryOp(Operation::kRegOpenKey, time, {.object = names.object});
  made.record.key = names.base;
  made.name = std::move(names.name);
  return made;
}
[[nodiscard]] Rec Query(std::int64_t time, std::uint64_t object = kKeyObject) {
  return RegistryOp(Operation::kRegQueryKey, time, {.object = object});
}
[[nodiscard]] Rec By(std::uint32_t pid, Rec made) {
  made.record.pid = pid;
  return made;
}
struct Served {
  std::uint32_t pid = kPid;
  const wchar_t* got = kCopy;
  const wchar_t* asked = kMachine;
};
// What shows that a process runs in a container: it opens kServed by `asked` at `time`, and two
// queries at the next two times are on the control block of `got`.
[[nodiscard]] std::vector<Rec> Serve(std::int64_t time, const Served& served = {}) {
  std::vector<Rec> made{By(served.pid, Open(time, {.object = kServed, .name = served.asked}))};
  Rec block = Make(Operation::kKcbName, Source::kKernelRegistry, time);
  block.record.object = kBlock;
  block.name = served.got;
  made.push_back(block);
  for (const std::int64_t at : {time + 1, time + 2}) {
    made.push_back(By(served.pid, Query(at, kServed)));
    Rec event = Make(Operation::kKcbOperation, Source::kKernelRegistry, at);
    event.record.object = kBlock;
    event.record.info = detail::ClassicOpcode(Operation::kRegQueryKey);
    made.push_back(event);
  }
  return made;
}
[[nodiscard]] std::vector<Rec> Then(std::vector<Rec> first, const std::vector<Rec>& more) {
  first.insert(first.end(), more.begin(), more.end());
  return first;
}

void ExpectNotCaptured(const Row& row) {
  EXPECT_FALSE(row.path.starts_with(L"\\REGISTRY")) << row.path;
  EXPECT_TRUE(row.path.empty() || row.Has(event_flag::kPartialPath)) << row.path;
}

TEST(MergeContainersTest, AKeyThatAProcessInAContainerOpenedHasNoNameAfterItsOpen) {
  const std::vector<Row> rows = BothOrders(
      Then(Serve(kT), {Open(kT + 3), Query(kT + 4),
                       Open(kLater + 1, {.object = kBelow, .base = kKeyObject, .name = L"Sub"}),
                       Query(kLater + 2, kBelow),
                       RegistryOp(Operation::kRegCloseKey, kLater + 3, {.object = kKeyObject})}));
  ASSERT_EQ(rows.size(), 8U);
  EXPECT_EQ(rows.at(1).path, kCopy);
  EXPECT_EQ(rows.at(2).path, kCopy);
  EXPECT_EQ(rows.at(3).path, kMachine) << "the name asked for";
  EXPECT_EQ(rows.at(5).path, L"Sub");
  for (std::size_t later = 4; later < rows.size(); ++later) {
    ExpectNotCaptured(rows.at(later));
  }
}

TEST(MergeContainersTest, AMarkedProcessCountsOnceHoweverManyItsKeys) {
  MergeRig rig;
  EXPECT_EQ(rig.merger().key_block_counts().containers, 0U);
  rig.AddAll(Then(Serve(kT), Serve(kLater)));
  static_cast<void>(rig.Finish());
  EXPECT_EQ(rig.merger().key_block_counts().containers, 1U);
}

// A joined name rests on the base's: a control block gave this one, another process that one.
TEST(MergeContainersTest, AKeyOpenedBelowACertainNameHasOne) {
  std::vector<Row> rows =
      BothOrders(Then(Serve(kT), {Open(kT + 3, {.object = kBelow, .base = kServed, .name = L"Sub"}),
                                  Query(kT + 4, kBelow)}));
  EXPECT_EQ(rows.at(3).path, std::wstring(kCopy) + L"\\Sub");
  EXPECT_EQ(rows.at(4).path, std::wstring(kCopy) + L"\\Sub");
  rows = BothOrders(
      Then(Serve(kT), {By(kChild, Open(kT + 3, {.object = kHostKey})),
                       Open(kT + 4, {.object = kBelow, .base = kHostKey, .name = L"Sub"}),
                       Query(kLater + 1, kBelow)}));
  EXPECT_EQ(rows.at(5).path, std::wstring(kMachine) + L"\\Sub");
}

TEST(MergeContainersTest, AKeyOpenedByAWholeNameRestsOnItWhateverTheBase) {
  const std::vector<Row> rows = BothOrders(Then(
      Serve(kT), {By(kChild, Open(kT + 3, {.object = kHostKey})),
                  Open(kT + 4, {.object = kBelow, .base = kHostKey}), Query(kLater + 1, kBelow)}));
  EXPECT_EQ(rows.at(4).path, kMachine) << "the name asked for";
  ExpectNotCaptured(rows.back());
}

TEST(MergeContainersTest, AnotherProcesssKeyBelowOneAContainerOpenedHasNoName) {
  MergeRig rig;
  rig.AddAll(
      {Open(kT), By(kChild, Open(kT + 1, {.object = kBelow, .base = kKeyObject, .name = L"Sub"}))});
  static_cast<void>(rig.Finish());
  rig.AddAll(Serve(kT + 2));
  rig.Add(By(kChild, Query(kLater + 1, kBelow)));
  ExpectNotCaptured(rig.Finish().back());
}

// The operations count before they leave the window, for keys opened long before too.
TEST(MergeContainersTest, TheNamesGoFromTheRowsStillHeld) {
  MergeRig rig;
  rig.AddAll({Open(kT), Query(kT + 1)});
  rig.merger().Advance(kT + kWindow + 1);
  rig.Add(Query(kT + kWindow));
  rig.AddAll(Serve(kT + kWindow + 1));
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 6U);
  EXPECT_EQ(rows.at(1).path, kMachine) << "stored before they came";
  ExpectNotCaptured(rows.at(2));
}

TEST(MergeContainersTest, TheProcessesItStartedAreInTheContainerToo) {
  Rec grandchild = ProcessStart(kLater + 2, {.pid = kGrandchild, .create_time = 2}, kImage);
  grandchild.record.info2 = kChild;
  const std::vector<Row> rows = BothOrders(
      Then(Serve(kT + 2), {ProcessStart(kT, {.pid = kChild, .create_time = 1}, kImage),
                           By(kChild, Open(kT + 1)), By(kChild, Query(kLater + 1)), grandchild,
                           By(kGrandchild, Open(kT + kStep, {.object = kBelow})),
                           By(kGrandchild, Query(kT + kStep + 1, kBelow))}));
  ExpectNotCaptured(rows.back());
  for (const Row& row : rows) {
    if (row.event.kind == EventKind::kRegQueryKey && row.path != kCopy) {
      ExpectNotCaptured(row);
    }
  }
}

// The kernel session's record of a start, and its list of what ran before, tell the parent alone.
TEST(MergeContainersTest, TheKernelSessionsRecordsTellTheParentToo) {
  for (const Operation operation :
       {Operation::kKernelProcessStart, Operation::kKernelProcessRundown}) {
    const Rec child =
        test::KernelProcess(operation, kT + 3, {.pid = kChild}, L"mock.exe", L"mock.exe");
    MergeRig rig;
    rig.AddAll(Then(Serve(kT), {child, By(kChild, Open(kT + 4)), By(kChild, Query(kLater + 1))}));
    ExpectNotCaptured(rig.Finish().back());
  }
}

TEST(MergeContainersTest, AListedProcessCountsThroughItsParentsUnlessTheParentIsNewer) {
  for (const std::uint64_t parent_created : {1U, 3U}) {
    OpenObjects open;
    open.processes = {
        {.key = {.pid = kGrandchild, .create_time = 4}, .parent_pid = kChild, .name = L"c.exe"},
        {.key = {.pid = kChild, .create_time = 2}, .parent_pid = kPid, .name = L"b.exe"},
        {.key = {.pid = kPid, .create_time = parent_created}, .parent_pid = 0, .name = L"a.exe"}};
    MergeRig rig(test::MillisecondOptions(), open);
    rig.AddAll(Serve(kT));
    rig.AddAll({By(kGrandchild, Open(kT + 3)), By(kGrandchild, Query(kT + 4))});
    const Row row = rig.Finish().back();
    if (parent_created == 1) {
      ExpectNotCaptured(row);
    } else {
      EXPECT_EQ(row.path, kMachine) << "that PID is another process's now";
    }
  }
}

TEST(MergeContainersTest, OtherProcessesKeepTheirNames) {
  OpenObjects open;
  open.processes = {{.key = {.pid = kPid, .create_time = 2}, .parent_pid = kChild, .name = L"a"},
                    {.key = {.pid = kChild, .create_time = 1}, .parent_pid = 0, .name = L"b"}};
  MergeRig rig(test::MillisecondOptions(), open);
  rig.AddAll(Serve(kT));
  rig.AddAll({By(kChild, Open(kT + 3, {.object = kHostKey})), Query(kT + 4, kHostKey)});
  EXPECT_EQ(rig.Finish().back().path, kMachine) << "the parent's key, used by the process";
}

// A service of the host can use a container's keys: it asked for the copy, or another process did.
TEST(MergeContainersTest, OnlyAKeyAskedForByAHostsNameShowsAContainer) {
  std::vector<Rec> others_key = Serve(kT, {.pid = kChild});
  for (Rec& rec : others_key) {
    if (rec.record.operation == Operation::kRegQueryKey) {
      rec.record.pid = kPid;
    }
  }
  std::vector<Rec> no_open = Serve(kT);
  no_open.erase(no_open.begin());
  for (const std::vector<Rec>& serve :
       {Serve(kT, {.asked = kCopy}), Serve(kT, {.got = L"\\REGISTRY\\WCX\\MOCK"}), others_key,
        no_open}) {
    EXPECT_EQ(BothOrders(Then(serve, {Open(kT + 3), Query(kT + 4)})).back().path, kMachine);
  }
}

TEST(MergeContainersTest, TheNextProcessOfItsPidIsNotInTheContainer) {
  MergeRig rig;
  rig.Add(ProcessStart(kT, {.pid = kChild, .create_time = 1}, kImage));
  rig.AddAll(Serve(kT + 1, {.pid = kChild}));
  rig.Add(ProcessStop(kT + 4, {.pid = kChild}));
  static_cast<void>(rig.Finish());
  rig.AddAll({ProcessStart(kLater + 1, {.pid = kChild, .create_time = 2}, kImage),
              By(kChild, Open(kLater + 2)), By(kChild, Query(kT + kStep))});
  EXPECT_EQ(rig.Finish().back().path, kMachine);
}

TEST(MergeContainersTest, ANameReadFromTheKeyItselfStays) {
  detail::MergeOptions options = test::MillisecondOptions();
  options.await_open_keys = true;
  MergeRig rig(options);
  rig.AddAll(Serve(kT));
  rig.AddAll({Open(kT + 3), Query(kT + kStep + 1)});
  rig.merger().SetOpenKeys(
      {.time = kT + kStep, .end = kT + kStep, .keys = {{.object = kKeyObject, .name = kCopy}}});
  rig.merger().SettleOpenKeys({});
  EXPECT_EQ(rig.Finish().back().path, kCopy);
}

// Which one it was is not known any more, whether it is an opener of the past or still runs.
TEST(MergeContainersTest, OnceOneIsInAContainerAnEvictedProcessCountsAsOne) {
  for (const bool in_container : {false, true}) {
    detail::MergeOptions options = test::MillisecondOptions();
    options.processes.instances = 2;
    MergeRig rig(options);
    rig.Add(By(kChild, Open(kT)));
    if (in_container) {
      rig.AddAll(Serve(kT + 1));
    }
    rig.AddAll({By(kGrandchild, Query(kT + 4)), By(kGrandchild + 4, Query(kLater + 1)),
                By(kGrandchild + 4, Query(kLater + 2)), Open(kLater + 3, {.object = kHostKey}),
                Query(kLater + 4, kHostKey)});
    const std::vector<Row> rows = rig.Finish();
    for (const std::size_t from_end : {std::size_t{1}, std::size_t{3}}) {
      const Row& row = rows.at(rows.size() - from_end);
      if (in_container) {
        ExpectNotCaptured(row);
      } else {
        EXPECT_EQ(row.path, kMachine);
      }
    }
  }
}

// It exited, as the kernel session alone tells: the next one of its PID is another process.
TEST(MergeContainersTest, AnExitEndsTheMarkOfAnEvictedProcess) {
  detail::MergeOptions options = test::MillisecondOptions();
  options.processes.instances = 2;
  MergeRig rig(options);
  rig.AddAll(Serve(kT));
  rig.AddAll({By(kGrandchild, Query(kT + 4)), By(kGrandchild + 4, Query(kLater + 1))});
  static_cast<void>(rig.Finish());
  rig.Add(test::KernelProcess(Operation::kKernelProcessEnd, kLater + 2, {.pid = kPid}, L"mock.exe",
                              L"mock.exe"));
  static_cast<void>(rig.Finish());
  rig.AddAll({Open(kLater + 3), Query(kLater + 4)});
  EXPECT_EQ(rig.Finish().back().path, kMachine);
}

}  // namespace
}  // namespace qi::capture
