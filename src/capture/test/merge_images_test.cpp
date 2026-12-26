// The Merger's module lists: the start's rundown, and the loads and unloads of both sessions.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "merge_rig.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"

namespace qi::capture {
namespace {

using test::BothOrders;
using test::KernelProcess;
using test::kPid;
using test::kStep;
using test::kT;
using test::kUserAddress;
using test::Make;
using test::MergeRig;
using test::Rec;
using test::RegistryOp;
using test::Row;

constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'1000;
constexpr std::uint64_t kCreateTime = 133'000'000'000'000'000;
constexpr const wchar_t* kImage = L"\\Device\\Mock\\mock.exe";

[[nodiscard]] Rec Image(Operation operation, std::uint64_t base, std::wstring path,
                        std::int64_t time) {
  constexpr std::uint64_t kImageBytes = 0x10000;
  Rec made = Make(operation, Source::kProcess, time);
  made.record.key = base;
  made.record.value = kImageBytes;
  made.name = std::move(path);
  return made;
}

TEST(MergeImagesTest, AStacksFramesNameTheModulesLoadedAtItsTime) {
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

[[nodiscard]] Rec Listed(std::uint64_t base, std::wstring path, std::int64_t time) {
  Rec made = Image(Operation::kKernelImageRundown, base, std::move(path), time);
  made.record.source = Source::kKernelImage;
  made.channel = Channel::kKernel;
  return made;
}

[[nodiscard]] Rec QueryAt(std::int64_t time, std::vector<std::uint64_t> stack) {
  Rec made = RegistryOp(Operation::kRegQueryKey, time, {.object = kKeyObject});
  made.stack = std::move(stack);
  return made;
}

TEST(MergeImagesTest, TheImagesOfTheStartsRundownNameFramesAndMakeNoRow) {
  constexpr std::uint64_t kDriver = 0xFFFF'F800'0000'0000;
  Rec driver = Listed(kDriver, L"mock.sys", kT);
  driver.record.pid = 0;
  const std::vector<Row> rows = BothOrders(
      {driver, Listed(kUserAddress, L"early.dll", kT), QueryAt(kT + 1, {kDriver, kUserAddress}),
       Image(Operation::kImageUnload, kUserAddress, L"", kT + 2)});
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.front().modules, (std::vector<std::wstring>{L"mock.sys", L"early.dll"}));
  EXPECT_EQ(rows.back().path, L"early.dll") << "a listed image's unload has its path";
}

[[nodiscard]] OpenObjects ListedProcess() {
  OpenObjects open;
  open.processes.push_back(
      {.key = {.pid = kPid, .create_time = kCreateTime}, .parent_pid = 4, .name = L"mock.exe"});
  return open;
}

// The rundown goes on after the first rows: an image it lists later was loaded all along.
TEST(MergeImagesTest, AListedImageNamesTheFramesOfRowsBeforeItsRecord) {
  MergeRig rig(test::MillisecondOptions(), ListedProcess());
  rig.AddAll({QueryAt(kT, {kUserAddress}), Listed(kUserAddress, L"mock.dll", kT + (3 * kStep)),
              QueryAt(kT + (4 * kStep), {kUserAddress}),
              Image(Operation::kImageUnload, kUserAddress, L"", kT + (4 * kStep) + 1),
              QueryAt(kT + (4 * kStep) + 2, {kUserAddress})});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 4U);
  EXPECT_EQ(rows.at(0).modules, (std::vector<std::wstring>{L"mock.dll"}));
  EXPECT_EQ(rows.at(1).modules, (std::vector<std::wstring>{L"mock.dll"}));
  EXPECT_EQ(rows.at(3).modules, (std::vector<std::wstring>{L""})) << "unloaded";
}

// A process of the start's list exited before the sessions started, and another has its PID.
TEST(MergeImagesTest, TheImagesOfAReusedPidGoToItsNewProcess) {
  for (const std::int64_t at : {kT, kT + 2}) {
    MergeRig rig(test::MillisecondOptions(), ListedProcess());
    const Rec running =
        KernelProcess(Operation::kKernelProcessRundown, at, {.pid = kPid}, L"new.exe", L"new.exe");
    const Rec exe = Listed(kUserAddress, L"\\Device\\Mock\\new.exe", kT + 1);
    rig.AddAll(at == kT ? std::vector<Rec>{running, exe} : std::vector<Rec>{exe, running});
    rig.Add(QueryAt(kT + 3, {kUserAddress}));
    const std::vector<Row> rows = rig.Finish();
    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows.front().modules, (std::vector<std::wstring>{L"\\Device\\Mock\\new.exe"})) << at;
    EXPECT_EQ(rows.front().image, L"\\Device\\Mock\\new.exe") << at;
  }
}

// The listed process ended, and the start of the next one with its PID is still held.
TEST(MergeImagesTest, AnImageListedAfterItsProcessEndedWaitsForTheNextOne) {
  constexpr std::int64_t kLater = kT + test::kWindow;
  MergeRig rig(test::MillisecondOptions(), ListedProcess());
  rig.Add(KernelProcess(Operation::kKernelProcessEnd, kT, {.pid = kPid}, L"mock.exe", L""));
  static_cast<void>(rig.merger().Advance(kLater));
  rig.AddAll({KernelProcess(Operation::kKernelProcessStart, kLater, {.pid = kPid}, L"new.exe", L""),
              Listed(kUserAddress, L"\\Device\\Mock\\new.exe", kLater + 1),
              QueryAt(kLater + 2, {kUserAddress})});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_FALSE(rows.empty());
  EXPECT_EQ(rows.back().modules, (std::vector<std::wstring>{L"\\Device\\Mock\\new.exe"}));
  EXPECT_EQ(rows.back().image, L"\\Device\\Mock\\new.exe");
}

// The rundown can reach the merge after the other session's load.
TEST(MergeImagesTest, AListedImageDoesNotReplaceALoadedOne) {
  constexpr std::uint64_t kInside = 0x1000;
  for (const std::uint64_t listed :
       {kUserAddress, kUserAddress - kInside, kUserAddress + kInside}) {
    const std::vector<Row> rows =
        BothOrders({Image(Operation::kImageLoad, kUserAddress, L"new.dll", kT),
                    Listed(listed, L"old.dll", kT + 1), QueryAt(kT + 2, {kUserAddress})});
    ASSERT_EQ(rows.size(), 2U);
    EXPECT_EQ(rows.back().modules, (std::vector<std::wstring>{L"new.dll"})) << listed;
  }
}

[[nodiscard]] Rec KernelLoad(std::uint64_t base, std::wstring path, std::int64_t time) {
  Rec made = Listed(base, std::move(path), time);
  made.record.operation = Operation::kKernelImageLoad;
  return made;
}

// Loaded between the start's rundown and the other session's providers, over an image of the
// rundown whose unload no record shows.
TEST(MergeImagesTest, AnImageOnlyTheKernelSessionReportsNamesFramesAndMakesNoRow) {
  constexpr std::uint64_t kInside = 0x1000;
  const std::vector<Row> rows = BothOrders(
      {Listed(kUserAddress, L"old.dll", kT), KernelLoad(kUserAddress + kInside, L"new.dll", kT + 1),
       QueryAt(kT + 2, {kUserAddress + kInside, kUserAddress})});
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.front().modules, (std::vector<std::wstring>{L"new.dll", L""}));
}

// A listed DLL is unloaded, and another loaded at its place, before the other session's providers.
TEST(MergeImagesTest, AnUnloadOnlyTheKernelSessionReportsEndsTheModule) {
  Rec unload = Listed(kUserAddress, L"old.dll", kT + 2);
  unload.record.operation = Operation::kKernelImageUnload;
  const std::vector<Row> rows =
      BothOrders({Listed(kUserAddress, L"old.dll", kT), QueryAt(kT + 1, {kUserAddress}), unload,
                  QueryAt(kT + 3, {kUserAddress}), KernelLoad(kUserAddress, L"new.dll", kT + 4),
                  QueryAt(kT + 5, {kUserAddress})});
  ASSERT_EQ(rows.size(), 3U);
  EXPECT_EQ(rows.at(0).modules, (std::vector<std::wstring>{L"old.dll"}));
  EXPECT_EQ(rows.at(1).modules, (std::vector<std::wstring>{L""}));
  EXPECT_EQ(rows.at(2).modules, (std::vector<std::wstring>{L"new.dll"}));
}

TEST(MergeImagesTest, ALateKernelUnloadLeavesTheNewerImageAtItsBase) {
  MergeRig rig;
  rig.AddAll({Image(Operation::kImageLoad, kUserAddress, L"old.dll", kT),
              Image(Operation::kImageUnload, kUserAddress, L"", kT + 2),
              Image(Operation::kImageLoad, kUserAddress, L"new.dll", kT + 3)});
  static_cast<void>(rig.merger().Advance(kT + 3 + test::kWindow));
  Rec unload = Listed(kUserAddress, L"old.dll", kT + 1);
  unload.record.operation = Operation::kKernelImageUnload;
  rig.AddAll({unload, QueryAt(kT + 4, {kUserAddress})});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 4U);
  EXPECT_EQ(rows.back().modules, (std::vector<std::wstring>{L"new.dll"}));
}

// The two sessions time one unload apart, either first; the manifest's row has the path.
TEST(MergeImagesTest, AnUnloadBothSessionsReportIsOneRowWithItsPath) {
  for (const std::int64_t kernel_at : {kT + 1, kT + 3}) {
    Rec unload = Listed(kUserAddress, L"mock.dll", kernel_at);
    unload.record.operation = Operation::kKernelImageUnload;
    const std::vector<Row> rows =
        BothOrders({Image(Operation::kImageLoad, kUserAddress, L"mock.dll", kT), unload,
                    Image(Operation::kImageUnload, kUserAddress, L"", kT + 2),
                    QueryAt(kT + 4, {kUserAddress})});
    ASSERT_EQ(rows.size(), 3U) << kernel_at;
    EXPECT_EQ(rows.at(1).path, L"mock.dll") << kernel_at;
    EXPECT_EQ(rows.at(2).modules, (std::vector<std::wstring>{L""}));
  }
}

// The two sessions time one load apart, either first; the row and its path come from the
// manifest's.
TEST(MergeImagesTest, ALoadBothSessionsReportIsOneRowAndOneModule) {
  for (const std::int64_t kernel_at : {kT, kT + 2}) {
    std::vector<Rec> recs{Image(Operation::kImageLoad, kUserAddress, L"mock.dll", kT + 1),
                          QueryAt(kT + 3, {kUserAddress}),
                          Image(Operation::kImageUnload, kUserAddress, L"", kT + kStep),
                          QueryAt(kT + kStep + 1, {kUserAddress})};
    recs.insert(kernel_at == kT ? recs.begin() : recs.begin() + 1,
                KernelLoad(kUserAddress, L"mock.dll", kernel_at));
    const std::vector<Row> rows = BothOrders(recs);
    ASSERT_EQ(rows.size(), 4U) << kernel_at;
    EXPECT_EQ(rows.at(0).path, L"mock.dll");
    EXPECT_EQ(rows.at(1).modules, (std::vector<std::wstring>{L"mock.dll"}));
    EXPECT_EQ(rows.at(2).path, L"mock.dll");
    EXPECT_EQ(rows.at(3).modules, (std::vector<std::wstring>{L""})) << "unloaded";
  }
}

TEST(MergeImagesTest, AKernelLoadLeavesTheModuleOfTheOtherSession) {
  const std::vector<Row> rows =
      BothOrders({Image(Operation::kImageLoad, kUserAddress, L"a.dll", kT),
                  KernelLoad(kUserAddress, L"b.dll", kT + 1), QueryAt(kT + 2, {kUserAddress})});
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.back().modules, (std::vector<std::wstring>{L"a.dll"}));
}

// Its image comes before or after the process's own rundown record.
TEST(MergeImagesTest, ARunningProcessTakesItsImagesPathFromTheRundown) {
  const Rec dll = Listed(kUserAddress + 0x100000, L"\\Device\\Mock\\other.dll", kT);
  const Rec exe = Listed(kUserAddress, kImage, kT + 1);
  for (const std::int64_t at : {kT, kT + 2}) {
    MergeRig rig;
    Rec running = KernelProcess(Operation::kKernelProcessRundown, at, {.pid = kPid}, L"mock.exe",
                                L"mock.exe");
    std::vector<Rec> recs{dll, exe, QueryAt(kT + 3, {})};
    recs.insert(at == kT ? recs.begin() : recs.end() - 1, running);
    rig.AddAll(recs);
    const std::vector<Row> rows = rig.Finish();
    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows.front().image, kImage) << at;
  }
}

}  // namespace
}  // namespace qi::capture
