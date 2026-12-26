#include "qi/snapshot/column_layout.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <string>
#include <vector>

#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {
namespace {

[[nodiscard]] std::vector<ProcessColumn> ColumnsOf(const ColumnLayout& layout) {
  std::vector<ProcessColumn> columns;
  for (const ShownColumn& shown : layout.columns()) {
    columns.push_back(shown.column);
  }
  return columns;
}

TEST(ColumnLayoutTest, TheDefaultLayoutShowsThirteenColumns) {
  const std::vector<ProcessColumn> expected{
      ProcessColumn::kName,         ProcessColumn::kPid,
      ProcessColumn::kCpu,          ProcessColumn::kMemoryPercent,
      ProcessColumn::kPrivateBytes, ProcessColumn::kWorkingSet,
      ProcessColumn::kIo,           ProcessColumn::kDisk,
      ProcessColumn::kNetwork,      ProcessColumn::kUser,
      ProcessColumn::kGdiObjects,   ProcessColumn::kUserObjects,
      ProcessColumn::kDescription};
  EXPECT_EQ(ColumnsOf(ColumnLayout()), expected);
  EXPECT_EQ(expected.size(), kDefaultColumnCount);
  const std::array<ProcessColumn, 3> added{ProcessColumn::kMemoryPercent, ProcessColumn::kNetwork,
                                           ProcessColumn::kDisk};
  EXPECT_TRUE(ColumnLayout().WithShown({}).WithShown(added).Requested().empty())
      << "the process list and the counters sessions have them";
}

TEST(ColumnLayoutTest, HiddenColumnsAreNotRequested) {
  EXPECT_EQ(ColumnLayout().Requested(), ColumnSet().With(Column::kUser).With(Column::kGuiObjects))
      << "the default columns";
  const ColumnLayout none = ColumnLayout().WithShown({});
  EXPECT_EQ(ColumnsOf(none), std::vector{ProcessColumn::kName}) << "the Process column stays";
  EXPECT_TRUE(none.Requested().empty());
  const std::array<ProcessColumn, 7> read{ProcessColumn::kUser,        ProcessColumn::kImagePath,
                                          ProcessColumn::kUserObjects, ProcessColumn::kJob,
                                          ProcessColumn::kPackage,     ProcessColumn::kProtection,
                                          ProcessColumn::kServices};
  EXPECT_EQ(none.WithShown(read).Requested(), ColumnSet()
                                                  .With(Column::kUser)
                                                  .With(Column::kImagePath)
                                                  .With(Column::kGuiObjects)
                                                  .With(Column::kJob)
                                                  .With(Column::kPackage)
                                                  .With(Column::kProtection)
                                                  .With(Column::kServices));
  const std::array<ProcessColumn, 1> cpu{ProcessColumn::kCpu};
  EXPECT_TRUE(none.WithShown(cpu).Requested().empty()) << "the process list has it";
}

// The columns of a process's file need no snapshot column, and only a shown one needs the file.
TEST(ColumnLayoutTest, TheFileColumnsSayWhatTheyNeed) {
  EXPECT_EQ(ColumnLayout().Files(), FileNeeds{.version = true}) << "Description shows by default";
  const ColumnLayout none = ColumnLayout().WithShown({});
  EXPECT_EQ(none.Files(), FileNeeds{});
  const std::array<ProcessColumn, 1> signer{ProcessColumn::kSigner};
  EXPECT_EQ(none.WithShown(signer).Files(), FileNeeds{.signature = true});
  const std::array<ProcessColumn, 2> version{ProcessColumn::kCompany, ProcessColumn::kVersion};
  EXPECT_EQ(none.WithShown(version).Files(), FileNeeds{.version = true});
  EXPECT_TRUE(none.WithShown(version).Requested().empty());
}

TEST(ColumnLayoutTest, ShownColumnsKeepTheirPlacesAndWidths) {
  constexpr int kWidth = 77;
  const std::array<ShownColumn, 4> given{{{.column = ProcessColumn::kCpu, .width = kWidth},
                                          {.column = ProcessColumn::kName, .width = 5},
                                          {.column = ProcessColumn::kPid, .width = 100000},
                                          {.column = ProcessColumn::kCpu, .width = 1}}};
  const ColumnLayout layout(given);
  EXPECT_EQ(layout.columns(),
            (std::vector<ShownColumn>{{.column = ProcessColumn::kCpu, .width = kWidth},
                                      {.column = ProcessColumn::kName, .width = kNarrowestColumn},
                                      {.column = ProcessColumn::kPid, .width = kWidestColumn}}))
      << "no repeat, widths held in range";
  const std::array<ProcessColumn, 3> chosen{ProcessColumn::kThreads, ProcessColumn::kIo,
                                            ProcessColumn::kCpu};
  const ColumnLayout changed = layout.WithShown(chosen);
  EXPECT_EQ(ColumnsOf(changed), (std::vector{ProcessColumn::kCpu, ProcessColumn::kName,
                                             ProcessColumn::kIo, ProcessColumn::kThreads}));
  EXPECT_EQ(changed.columns().front().width, kWidth);
}

TEST(ColumnLayoutTest, ColumnSetsSaveLoadRenameAndDelete) {
  const ColumnLayout other = ColumnLayout().WithShown({});
  ColumnSets sets = Saved({}, L"First", ColumnLayout());
  sets = Saved(std::move(sets), L"second", ColumnLayout());
  sets = Saved(std::move(sets), L"FIRST", other);
  ASSERT_EQ(sets.size(), 2U) << "the same name without case: replaced";
  EXPECT_EQ(sets.front(), (NamedColumns{.name = L"First", .columns = other}));
  EXPECT_EQ(Renamed(sets, L"First", L"SECOND"), sets) << "another set has the name";
  EXPECT_EQ(Renamed(sets, L"none", L"third"), sets);
  EXPECT_EQ(Renamed(sets, L"first", L"FIRST").front().name, L"FIRST");
  EXPECT_EQ(Renamed(sets, L"first", L"third").front().name, L"third");
  sets = Deleted(std::move(sets), L"Second");
  EXPECT_EQ(sets.size(), 1U);
  for (std::size_t i = 0; i < 2 * kMostColumnSets; ++i) {
    sets = Saved(std::move(sets), L"mock" + std::to_wstring(i), other);
  }
  EXPECT_EQ(sets.size(), kMostColumnSets);
}

TEST(ColumnLayoutTest, ASetNameIsCleaned) {
  EXPECT_EQ(CleanSetName(L"  two words \r\n"), L"two words");
  EXPECT_EQ(CleanSetName(L" \t "), L"");
  EXPECT_EQ(CleanSetName(std::wstring(L"a") + wchar_t{0xD800} + L"b" + wchar_t{0xDC00}), L"ab");
  const std::wstring pair{wchar_t{0xD83D}, wchar_t{0xDE00}};
  EXPECT_EQ(CleanSetName(pair), pair);
  EXPECT_EQ(CleanSetName(std::wstring(1000, L'x')).size(), kLongestSetName);
  // A pair that would pass the limit is left out whole.
  const std::wstring full(kLongestSetName - 1, L'x');
  EXPECT_EQ(CleanSetName(full + pair), full);
  EXPECT_EQ(CleanSetName(full.substr(1) + pair), full.substr(1) + pair);
}

}  // namespace
}  // namespace qi::snapshot
