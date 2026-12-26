// The command line of a process whose Process record can have cut it: read from the process, or
// marked.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "command_line_reads.h"
#include "merge_rig.h"
#include "qi/capture/event.h"
#include "qi/capture/known_process.h"
#include "qi/capture/open_objects.h"

namespace qi::capture {
namespace {

using detail::CommandLineReads;
using test::KernelProcess;
using test::kPid;
using test::kT;
using test::Make;
using test::MergeRig;
using test::ProcessStart;
using test::Row;

constexpr std::uint32_t kChild = 5000;
constexpr std::uint64_t kCreateTime = 133'000'000'000'000'000;
constexpr const wchar_t* kImage = L"\\Device\\Mock\\mock.exe";

// What a read of the process's command line gives, and whether the row takes it.
struct CutCase {
  const char* name = "";
  std::int64_t kernel_time = kT + 1;
  wchar_t text = L'x';
  std::uint64_t create_time = kCreateTime;
  bool read = true;
  bool taken = false;
};

// Reads that run when the test drains them.
[[nodiscard]] std::shared_ptr<CommandLineReads> Lines(CommandLineReads::Read read) {
  return std::make_shared<CommandLineReads>(
      std::move(read), [](const std::shared_ptr<CommandLineReads>& /*reads*/) {});
}

TEST(MergeCommandLineTest, ACutCommandLineIsReadFromTheProcessItIsOf) {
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
    const auto lines = Lines([&](std::uint32_t pid) -> std::optional<RunningCommandLine> {
      EXPECT_EQ(pid, kChild);
      ++reads;
      return RunningCommandLine{.create_time = with.create_time,
                                .text = std::wstring(kCut, with.text) + L" tail"};
    });
    options.command_lines = lines.get();
    MergeRig rig(options);
    rig.AddAll({ProcessStart(kT, {.pid = kChild, .create_time = kCreateTime}, kImage),
                KernelProcess(Operation::kKernelProcessStart, with.kernel_time, {.pid = kChild},
                              L"mock.exe", cut),
                KernelProcess(Operation::kKernelProcessStart, kT + 2, {.pid = kChild + 4}, L"b.exe",
                              L"short")});
    EXPECT_EQ(reads, 0) << "a read waits for Drain";
    if (with.read) {
      lines->Drain({});
      rig.merger().TakeCommandLines();
    }
    const std::vector<Row> rows = rig.Finish();
    lines->Drain({});
    rig.merger().TakeCommandLines();
    EXPECT_EQ(reads, 1);
    EXPECT_EQ(rows.at(1).command_line, with.taken ? cut + L" tail" : cut);
    EXPECT_FALSE(rows.at(0).Has(event_flag::kCutCommandLine)) << "the parent's";
    EXPECT_EQ(rows.at(1).Has(event_flag::kCutCommandLine), !with.taken);
    for (const Row& row : rows) {
      EXPECT_EQ(row.Has(event_flag::kCutDetail), !with.taken);
    }
  }
}

// The listed process of a rundown record is the one whose create time the read must have.
TEST(MergeCommandLineTest, ARunningProcessTakesItsWholeCommandLine) {
  constexpr std::size_t kCut = 1023;
  const std::wstring cut(kCut, L'x');
  OpenObjects open;
  open.processes.push_back(
      {.key = {.pid = kPid, .create_time = kCreateTime}, .parent_pid = 4, .name = L"mock.exe"});
  for (const bool same : {true, false}) {
    detail::MergeOptions options = test::MillisecondOptions();
    const auto lines = Lines([&](std::uint32_t /*pid*/) -> std::optional<RunningCommandLine> {
      return RunningCommandLine{.create_time = kCreateTime + (same ? 0U : 1U),
                                .text = cut + L" tail"};
    });
    options.command_lines = lines.get();
    MergeRig rig(options, open);
    rig.AddAll(
        {KernelProcess(Operation::kKernelProcessRundown, kT, {.pid = kPid}, L"mock.exe", cut),
         Make(Operation::kThreadStart, Source::kProcess, kT + 1)});
    lines->Drain({});
    rig.merger().TakeCommandLines();
    const Row row = rig.Finish().at(0);
    EXPECT_EQ(row.command_line, same ? cut + L" tail" : cut);
    EXPECT_EQ(row.Has(event_flag::kCutCommandLine), !same);
  }
}

// The parent's cut line does not mark the whole one of the process it starts.
TEST(MergeCommandLineTest, ACutParentStartsAProcessWhoseLineIsWhole) {
  constexpr std::size_t kCut = 1023;
  MergeRig rig;
  rig.AddAll({KernelProcess(Operation::kKernelProcessRundown, kT, {.pid = kPid}, L"mock.exe",
                            std::wstring(kCut, L'x')),
              ProcessStart(kT + 1, {.pid = kChild, .create_time = kCreateTime}, kImage),
              KernelProcess(Operation::kKernelProcessStart, kT + 2, {.pid = kChild}, L"mock.exe",
                            L"mock /short")});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_TRUE(rows.at(0).Has(event_flag::kCutCommandLine)) << "the parent's row";
  EXPECT_FALSE(rows.at(0).Has(event_flag::kCutDetail));
  EXPECT_FALSE(rows.at(1).Has(event_flag::kCutCommandLine));
  EXPECT_FALSE(rows.at(1).Has(event_flag::kCutDetail));
}

struct LineTexts {
  std::wstring recorded;  // The record's.
  std::wstring whole;     // The process's; empty when it is gone.
};

[[nodiscard]] Row StartRow(const LineTexts& texts, int& reads) {
  detail::MergeOptions options = test::MillisecondOptions();
  const auto lines = Lines([&](std::uint32_t /*pid*/) -> std::optional<RunningCommandLine> {
    ++reads;
    return texts.whole.empty()
               ? std::nullopt
               : std::optional(RunningCommandLine{.create_time = kCreateTime, .text = texts.whole});
  });
  options.command_lines = lines.get();
  MergeRig rig(options);
  rig.AddAll({ProcessStart(kT, {.pid = kChild, .create_time = kCreateTime}, kImage),
              KernelProcess(Operation::kKernelProcessStart, kT + 1, {.pid = kChild}, L"mock.exe",
                            texts.recorded)});
  lines->Drain({});
  rig.merger().TakeCommandLines();
  return rig.Finish().at(1);
}

// Windows cuts at 512 or 1024 characters, by build, the last a terminator or not.
TEST(MergeCommandLineTest, EveryLengthThatCanBeCutIsReadAndMarkedWhenItCannotBe) {
  struct Length {
    std::size_t characters = 0;
    bool read = true;
    bool marked = true;
  };
  for (const Length& length :
       {Length{.characters = 510, .read = false, .marked = false}, Length{.characters = 511},
        Length{.characters = 512}, Length{.characters = 513, .marked = false},
        Length{.characters = 1023}, Length{.characters = 1024}}) {
    SCOPED_TRACE(length.characters);
    const std::wstring recorded(length.characters, L'x');
    const std::wstring longer = recorded + L" tail";
    int reads = 0;
    const Row cut = StartRow({.recorded = recorded, .whole = longer}, reads);
    EXPECT_EQ(cut.detail, length.read ? longer : recorded);
    EXPECT_FALSE(cut.Has(event_flag::kCutCommandLine));
    const Row whole = StartRow({.recorded = recorded, .whole = recorded}, reads);
    EXPECT_EQ(whole.detail, recorded);
    EXPECT_FALSE(whole.Has(event_flag::kCutCommandLine));
    const Row gone = StartRow({.recorded = recorded, .whole = {}}, reads);
    EXPECT_EQ(gone.detail, recorded);
    EXPECT_EQ(gone.Has(event_flag::kCutCommandLine), length.marked);
    EXPECT_EQ(reads, length.read ? 3 : 0);
  }
}

TEST(MergeCommandLineTest, ACutTextEndsInATerminatorOrInHalfACharacter) {
  constexpr wchar_t kHigh = 0xD83D;
  constexpr wchar_t kLow = 0xDE00;
  const std::wstring text(511, L'x');
  int reads = 0;
  const std::wstring whole = text + L"yz";
  EXPECT_EQ(StartRow({.recorded = text + L'\0', .whole = whole}, reads).detail, whole);
  EXPECT_EQ(StartRow({.recorded = text + L'\0', .whole = {}}, reads).detail, text)
      << "without its terminator";
  const std::wstring pair = text + kHigh + kLow + L" tail";
  EXPECT_EQ(StartRow({.recorded = text + kHigh, .whole = pair}, reads).detail, pair);
}

}  // namespace
}  // namespace qi::capture
