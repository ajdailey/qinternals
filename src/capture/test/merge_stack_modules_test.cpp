// The modules of a stack's frames when the same addresses come again: the ones of the row's process
// at the row's time, not the ones an earlier row's frames had.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "merge_rig.h"
#include "qi/capture/event.h"
#include "qi/capture/raw_record.h"

namespace qi::capture {
namespace {

using test::BothOrders;
using test::kPid;
using test::kStep;
using test::kT;
using test::kUserAddress;
using test::Make;
using test::MergeRig;
using test::ProcessStart;
using test::ProcessStop;
using test::Rec;
using test::RegistryOp;
using test::Row;

constexpr std::uint64_t kDriver = 0xFFFF'F800'0000'0000;
constexpr std::uint64_t kDll = kUserAddress - 0x1000;
constexpr std::uint64_t kImageBytes = 0x10000;

using Names = std::vector<std::wstring>;

// An image of kImageBytes at `base`.
struct Image {
  std::uint64_t base = 0;
  std::wstring path{};
  std::uint32_t pid = kPid;
};

[[nodiscard]] Rec Load(std::int64_t time, Image image) {
  Rec made = Make(Operation::kImageLoad, Source::kProcess, time);
  made.record.pid = image.pid;
  made.record.key = image.base;
  made.record.value = kImageBytes;
  made.name = std::move(image.path);
  return made;
}

[[nodiscard]] Rec Unload(std::int64_t time, std::uint64_t base) {
  Rec made = Load(time, {.base = base});
  made.record.operation = Operation::kImageUnload;
  return made;
}

// A row with a kernel and a user frame, always the same two.
[[nodiscard]] Rec Query(std::int64_t time) {
  constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'1000;
  Rec made = RegistryOp(Operation::kRegQueryKey, time, {.object = kKeyObject});
  made.stack = {kDriver + 1, kUserAddress};
  return made;
}

[[nodiscard]] Rec Of(std::uint32_t pid, Rec rec) {
  rec.record.pid = pid;
  return rec;
}

// The modules of the Query rows of `recs`, the stacks checked.
[[nodiscard]] std::vector<Names> ModulesOf(std::vector<Rec> recs) {
  std::vector<Names> modules;
  for (const Row& row : BothOrders(std::move(recs))) {
    if (row.event.kind == EventKind::kRegQueryKey) {
      EXPECT_EQ(row.stack, Query(0).stack);
      modules.push_back(row.modules);
    }
  }
  return modules;
}

TEST(MergeStackModulesTest, AModuleLoadedBetweenTwoRowsNamesTheSecondsFrame) {
  EXPECT_EQ(ModulesOf({Query(kT), Query(kT + 1), Load(kT + 2, {.base = kDll, .path = L"a.dll"}),
                       Query(kT + 3), Query(kT + 4)}),
            (std::vector<Names>{{L"", L""}, {L"", L""}, {L"", L"a.dll"}, {L"", L"a.dll"}}));
}

TEST(MergeStackModulesTest, AModuleUnloadedBetweenTwoRowsNamesTheFirstsFrameOnly) {
  EXPECT_EQ(ModulesOf({Load(kT, {.base = kDll, .path = L"a.dll"}), Query(kT + 1),
                       Unload(kT + 2, kDll), Query(kT + 3)}),
            (std::vector<Names>{{L"", L"a.dll"}, {L"", L""}}));
}

// By an unload and a load, by a load at the same base, and by one that overlaps.
TEST(MergeStackModulesTest, AModuleReplacedBetweenTwoRowsNamesEachFrameByItsOwn) {
  const std::vector<Names> each{{L"", L"a.dll"}, {L"", L"b.dll"}};
  EXPECT_EQ(
      ModulesOf({Load(kT, {.base = kDll, .path = L"a.dll"}), Query(kT + 1), Unload(kT + 2, kDll),
                 Load(kT + 3, {.base = kDll, .path = L"b.dll"}), Query(kT + 4)}),
      each);
  EXPECT_EQ(ModulesOf({Load(kT, {.base = kDll, .path = L"a.dll"}), Query(kT + 1),
                       Load(kT + 2, {.base = kDll, .path = L"b.dll"}), Query(kT + 3)}),
            each);
  EXPECT_EQ(ModulesOf({Load(kT, {.base = kDll, .path = L"a.dll"}), Query(kT + 1),
                       Load(kT + 2, {.base = kDll - 0x1000, .path = L"b.dll"}), Query(kT + 3)}),
            each);
}

TEST(MergeStackModulesTest, ADriverLoadedBetweenTwoRowsNamesTheKernelFrame) {
  EXPECT_EQ(ModulesOf({Load(kT, {.base = kDll, .path = L"a.dll"}), Query(kT + 1),
                       Load(kT + 2, {.base = kDriver, .path = L"mock.sys", .pid = 4}),
                       Query(kT + 3), Unload(kT + 4, kDriver), Query(kT + 5)}),
            (std::vector<Names>{{L"", L"a.dll"}, {L"mock.sys", L"a.dll"}, {L"", L"a.dll"}}));
}

TEST(MergeStackModulesTest, TheSameAddressesInAnotherProcessHaveItsModules) {
  constexpr std::uint32_t kOther = kPid + 4;
  constexpr std::uint32_t kNone = kPid + 8;
  EXPECT_EQ(ModulesOf({Load(kT, {.base = kDll, .path = L"a.dll"}),
                       Load(kT + 1, {.base = kDll, .path = L"b.dll", .pid = kOther}), Query(kT + 2),
                       Of(kOther, Query(kT + 3)), Of(kNone, Query(kT + 4)), Query(kT + 5)}),
            (std::vector<Names>{{L"", L"a.dll"}, {L"", L"b.dll"}, {L"", L""}, {L"", L"a.dll"}}));
}

TEST(MergeStackModulesTest, AReusedPidHasTheModulesOfItsNewProcess) {
  constexpr std::uint64_t kCreated = 133'000'000'000'000'000;
  EXPECT_EQ(
      ModulesOf({ProcessStart(kT, {.pid = kPid, .create_time = kCreated}, L"a.exe"),
                 Load(kT + 1, {.base = kDll, .path = L"a.dll"}), Query(kT + 2),
                 ProcessStop(kT + 3, {.pid = kPid, .create_time = kCreated}),
                 ProcessStart(kT + 4, {.pid = kPid, .create_time = kCreated + 1}, L"b.exe"),
                 Query(kT + 5), Load(kT + 6, {.base = kDll, .path = L"b.dll"}), Query(kT + 7)}),
      (std::vector<Names>{{L"", L"a.dll"}, {L"", L""}, {L"", L"b.dll"}}));
}

// The halves of one stack and the whole of it, whichever comes first.
TEST(MergeStackModulesTest, AHalfAndTheWholeOfAStackHaveTheirOwnFrames) {
  constexpr std::uint64_t kMatch = 0x2B242BA;
  Rec split = Query(kT + 2);
  split.stack = {kDriver + 1};
  split.stack_match = kMatch;
  Rec user = Make(Operation::kUserStack, Source::kEventTracing, kT + 3);
  user.stack = {kUserAddress};
  user.stack_match = kMatch;
  Rec half = Query(kT + 4);
  half.stack = {kDriver + 1};
  half.stack_match = kMatch + 1;
  Rec user_only = Query(kT + kStep + 1);
  user_only.stack = {kUserAddress};
  const std::vector<Rec> loads{Load(kT, {.base = kDll, .path = L"a.dll"}),
                               Load(kT, {.base = kDriver, .path = L"mock.sys", .pid = 4})};
  MergeRig rig;
  rig.AddAll(loads);
  rig.AddAll({split, user, half, Query(kT + kStep), user_only});
  std::vector<Names> modules;
  std::vector<std::vector<std::uint64_t>> stacks;
  for (const Row& row : rig.Finish()) {
    if (row.event.kind == EventKind::kRegQueryKey) {
      modules.push_back(row.modules);
      stacks.push_back(row.stack);
    }
  }
  const Names whole{L"mock.sys", L"a.dll"};
  EXPECT_EQ(modules, (std::vector<Names>{whole, {L"mock.sys"}, whole, {L"a.dll"}}));
  const std::vector<std::uint64_t> all = Query(0).stack;
  EXPECT_EQ(stacks,
            (std::vector<std::vector<std::uint64_t>>{all, half.stack, all, user_only.stack}));
}

}  // namespace
}  // namespace qi::capture
