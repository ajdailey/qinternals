// The names of keys that a process in a Windows container opened.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "container_processes.h"
#include "merge_rig.h"
#include "process_tracker.h"
#include "qi/capture/event.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"
#include "qi/common/process_key.h"

namespace qi::capture {
namespace {

using test::BothOrders;
using test::kNotFound;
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
constexpr std::uint32_t kReparseGlobal = 0x368;
constexpr std::uint32_t kReparse = 0x104;
constexpr std::uint32_t kChild = 5000;
constexpr std::uint32_t kGrandchild = 6000;
constexpr const wchar_t* kMachine = L"\\REGISTRY\\MACHINE\\MOCK";
constexpr const wchar_t* kImage = L"\\Device\\Mock\\mock.exe";

struct Names {
  std::uint64_t object = kKeyObject;
  std::uint64_t base = 0;
  std::wstring name = kMachine;
};

[[nodiscard]] Rec Open(std::int64_t time, Names names = {}, std::uint32_t status = 0) {
  Rec made = RegistryOp(Operation::kRegOpenKey, time, {.object = names.object, .status = status});
  made.record.key = names.base;
  made.name = std::move(names.name);
  return made;
}
[[nodiscard]] Rec Query(std::int64_t time, std::uint64_t object = kKeyObject) {
  return RegistryOp(Operation::kRegQueryKey, time, {.object = object});
}
// The open that shows its process runs in a container.
[[nodiscard]] Rec Mark(std::int64_t time) {
  return Open(time, {.object = 0, .base = kKeyObject, .name = L"Sub"}, kReparseGlobal);
}
[[nodiscard]] Rec By(std::uint32_t pid, Rec made) {
  made.record.pid = pid;
  return made;
}

void ExpectNotCaptured(const Row& row) {
  EXPECT_FALSE(row.path.starts_with(L"\\REGISTRY")) << row.path;
  EXPECT_TRUE(row.path.empty() || row.Has(event_flag::kPartialPath)) << row.path;
}

TEST(MergeContainersTest, AKeyThatAMarkedProcessOpenedHasNoNameAfterItsOpen) {
  Rec create = Mark(kT);
  create.record.operation = Operation::kRegCreateKey;
  for (const Rec& mark : {Mark(kT), create}) {
    const std::vector<Row> rows =
        BothOrders({mark, Open(kT + 1), Query(kT + 2),
                    Open(kT + 3, {.object = kBelow, .base = kKeyObject, .name = L"Sub"}),
                    Query(kT + 4, kBelow),
                    RegistryOp(Operation::kRegCloseKey, kT + 5, {.object = kKeyObject})});
    ASSERT_EQ(rows.size(), 6U);
    EXPECT_EQ(rows.at(1).path, kMachine) << "the name asked for";
    ExpectNotCaptured(rows.at(2));
    EXPECT_EQ(rows.at(3).path, L"Sub");
    for (std::size_t later = 3; later < rows.size(); ++later) {
      ExpectNotCaptured(rows.at(later));
    }
  }
}

// The mark counts from its arrival, for keys opened long before too.
TEST(MergeContainersTest, AMarkTakesTheNamesFromTheRowsStillHeld) {
  MergeRig rig;
  rig.AddAll({Open(kT), Query(kT + 1)});
  rig.merger().Advance(kT + kWindow + 1);
  rig.AddAll({Query(kT + kWindow), Mark(kT + kWindow + 1), Query(kT + kWindow + 2)});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 5U);
  EXPECT_EQ(rows.at(1).path, kMachine) << "stored before the mark came";
  ExpectNotCaptured(rows.at(2));
  EXPECT_EQ(rows.at(3).path, L"Sub") << "the marking open itself";
  ExpectNotCaptured(rows.at(4));
}

TEST(MergeContainersTest, TheProcessesAMarkedOneStartedAreMarkedToo) {
  Rec grandchild = ProcessStart(kT + 4, {.pid = kGrandchild, .create_time = 2}, kImage);
  grandchild.record.info2 = kChild;
  const std::vector<Row> rows =
      BothOrders({ProcessStart(kT, {.pid = kChild, .create_time = 1}, kImage),
                  By(kChild, Open(kT + 1)), Mark(kT + 2), By(kChild, Query(kT + 3)), grandchild,
                  By(kGrandchild, Open(kT + kStep, {.object = kBelow})),
                  By(kGrandchild, Query(kT + kStep + 1, kBelow))});
  ExpectNotCaptured(rows.back());
  for (const Row& row : rows) {
    if (row.event.kind == EventKind::kRegQueryKey) {
      ExpectNotCaptured(row);
    }
  }
}

TEST(MergeContainersTest, AListedProcessIsMarkedThroughItsParentsUnlessTheParentIsNewer) {
  for (const std::uint64_t parent_created : {1U, 3U}) {
    OpenObjects open;
    open.processes = {
        {.key = {.pid = kGrandchild, .create_time = 4}, .parent_pid = kChild, .name = L"c.exe"},
        {.key = {.pid = kChild, .create_time = 2}, .parent_pid = kPid, .name = L"b.exe"},
        {.key = {.pid = kPid, .create_time = parent_created}, .parent_pid = 0, .name = L"a.exe"}};
    MergeRig rig(test::MillisecondOptions(), open);
    rig.AddAll({Mark(kT), By(kGrandchild, Open(kT + 1)), By(kGrandchild, Query(kT + 2))});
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
  rig.AddAll({Mark(kT), By(kChild, Open(kT + 1, {.object = kHostKey})), Query(kT + 2, kHostKey)});
  EXPECT_EQ(rig.Finish().back().path, kMachine) << "the parent's key, used by the marked process";
}

TEST(MergeContainersTest, OnlyARelativeOpenSentToTheHostMarks) {
  const Rec whole = Open(kT, {.object = 0}, kReparseGlobal);
  const Rec link = Open(kT, {.object = 0, .base = kKeyObject, .name = L"Sub"}, kReparse);
  const Rec failed = Open(kT, {.object = 0, .base = kKeyObject, .name = L"Sub"}, kNotFound);
  Rec query = Query(kT);
  query.record.status = kReparseGlobal;
  for (const Rec& other : {whole, link, failed, query}) {
    EXPECT_EQ(BothOrders({other, Open(kT + 1), Query(kT + 2)}).back().path, kMachine);
  }
}

TEST(MergeContainersTest, TheNextProcessOfAMarkedPidIsNotMarked) {
  MergeRig rig;
  rig.AddAll({ProcessStart(kT, {.pid = kChild, .create_time = 1}, kImage), By(kChild, Mark(kT + 1)),
              ProcessStop(kT + 2, {.pid = kChild})});
  static_cast<void>(rig.Finish());
  rig.AddAll({ProcessStart(kT + 3, {.pid = kChild, .create_time = 2}, kImage),
              By(kChild, Open(kT + 4)), By(kChild, Query(kT + kStep))});
  EXPECT_EQ(rig.Finish().back().path, kMachine);
}

TEST(MergeContainersTest, ANameReadFromTheKeyItselfStays) {
  detail::MergeOptions options = test::MillisecondOptions();
  options.await_open_keys = true;
  MergeRig rig(options);
  rig.AddAll({Mark(kT), Open(kT + 1), Query(kT + kStep + 1)});
  constexpr const wchar_t* kCopy = L"\\REGISTRY\\WC\\MOCK";
  rig.merger().SetOpenKeys(
      {.time = kT + kStep, .end = kT + kStep, .keys = {{.object = kKeyObject, .name = kCopy}}});
  rig.merger().SettleOpenKeys({});
  EXPECT_EQ(rig.Finish().back().path, kCopy);
}

// Which one it was is not known any more.
TEST(MergeContainersTest, OnceAProcessIsMarkedAnEvictedOneCountsAsMarked) {
  for (const bool marked : {false, true}) {
    detail::MergeOptions options = test::MillisecondOptions();
    options.processes.instances = 2;
    MergeRig rig(options);
    rig.Add(By(kChild, Open(kT)));
    if (marked) {
      rig.Add(Mark(kT + 1));
    }
    rig.AddAll({By(kGrandchild, Query(kT + 2)), By(kGrandchild + 4, Query(kT + 3)),
                By(kGrandchild + 4, Query(kT + 4))});
    const Row row = rig.Finish().back();
    if (marked) {
      ExpectNotCaptured(row);
    } else {
      EXPECT_EQ(row.path, kMachine);
    }
  }
}

}  // namespace
}  // namespace qi::capture
