// ProcessesController's saved choices beyond the order: the columns and their sets, the
// highlights, the heatmap, the update interval and the lower pane; the snapshot number and the
// selection's handle count; the marks of new and exiting rows; the CPU and commit figures.

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>

#include "processes_fixture.h"
#include "qi/common/error.h"
#include "qi/controllers/processes_controller.h"
#include "qi/history/published.h"
#include "qi/services/settings_service.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/highlight.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/system_snapshot.h"

namespace qi::controllers {
namespace {

using snapshot::Column;
using snapshot::ColumnLayout;
using snapshot::HighlightCategory;
using snapshot::HighlightPalette;
using snapshot::ProcessColumn;

// Every highlight and the default columns.
[[nodiscard]] snapshot::ColumnSet EveryHighlight() {
  return HighlightPalette()
      .Requested()
      .With(Column::kUser)
      .With(Column::kImagePath)
      .With(Column::kGuiObjects);
}

TEST_F(ProcessesControllerTest, TheSnapshotsReadWhatTheColumnsAndHighlightsNeed) {
  controller().Start();
  ASSERT_EQ(service().columns().size(), 1U);
  EXPECT_EQ(service().columns().back(), EveryHighlight());
  controller().SetColumns(ColumnLayout().WithShown({}));
  EXPECT_EQ(service().columns().back(), EveryHighlight().Without(Column::kGuiObjects));
  HighlightPalette own_only;
  for (const HighlightCategory category : snapshot::kHighlightCategories) {
    own_only.Switch(category, category == HighlightCategory::kOwn);
  }
  controller().SetHighlights(own_only);
  EXPECT_EQ(service().columns().back(),
            snapshot::ColumnSet().With(Column::kUser).With(Column::kImagePath))
      << "the filter's fields and the icons' path stay";
  const std::size_t calls = service().columns().size();
  controller().ToggleHeatmap();
  EXPECT_EQ(service().columns().size(), calls) << "the same columns: not sent again";
}

TEST_F(ProcessesControllerTest, HidingTheSortedColumnReturnsToTheTree) {
  controller().Start();
  ShowPair(Pair(1, {kMockProcess}));
  controller().SortBy(ProcessColumn::kCpu);
  service().CompleteArrange();
  dispatcher().Drain();
  const std::array<ProcessColumn, 1> pid{ProcessColumn::kPid};
  controller().SetColumns(ColumnLayout().WithShown(pid));
  EXPECT_EQ(controller().state().order, snapshot::ProcessOrder{});
  EXPECT_TRUE(service().arranging_busy());
  EXPECT_EQ(service().requests().back().order, snapshot::ProcessOrder{});
  service().CompleteArrange();
  dispatcher().Drain();
  // A column whose removal leaves the order is the view's work alone.
  controller().SetColumns(ColumnLayout().WithShown({}));
  EXPECT_EQ(service().arranging(), 0U);
  EXPECT_EQ(controller().state().columns, ColumnLayout().WithShown({}));
}

TEST_F(ProcessesControllerTest, HighlightsAndTheHeatmapRearrangeAndAreSaved) {
  constexpr std::uint64_t kPhysical = 4096;
  constexpr snapshot::Rgb kChosen = 0x123456;
  controller().Start();
  history::Latest pair = Pair(1, {kMockProcess});
  snapshot::SystemSnapshot system;
  system.memory = native::PerformanceCounters{.physical_total = kPhysical};
  pair.system = std::make_shared<const snapshot::SystemSnapshot>(system);
  ShowPair(pair);
  EXPECT_EQ(service().requests().back().own_sid, kMockSid);
  EXPECT_FALSE(service().requests().back().heatmap);
  controller().ToggleHeatmap();
  EXPECT_TRUE(service().arranging_busy());
  EXPECT_TRUE(service().requests().back().heatmap);
  EXPECT_EQ(service().requests().back().physical_bytes, kPhysical);
  service().CompleteArrange();
  dispatcher().Drain();
  HighlightPalette palette;
  palette.SetColor(HighlightCategory::kOwn, true, kChosen);
  controller().SetHighlights(palette);
  EXPECT_TRUE(service().arranging_busy());
  EXPECT_EQ(service().requests().back().highlights, palette);
  EXPECT_EQ(settings().processes_view().highlights, palette);
  EXPECT_TRUE(settings().processes_view().heatmap);
  const int saves = settings().view_saves();
  controller().SetHighlights(palette);
  EXPECT_EQ(settings().view_saves(), saves) << "no change, no save";
}

TEST_F(ProcessesControllerTest, ColumnSetsAreSavedLoadedRenamedAndDeleted) {
  const ColumnLayout narrow = ColumnLayout().WithShown({});
  controller().Start();
  controller().SaveColumnSet(L"  mock all ");
  controller().SetColumns(narrow);
  controller().SaveColumnSet(L"narrow");
  controller().SaveColumnSet(L"   ");
  EXPECT_EQ(controller().state().column_sets,
            (snapshot::ColumnSets{{.name = L"mock all", .columns = ColumnLayout()},
                                  {.name = L"narrow", .columns = narrow}}));
  controller().LoadColumnSet(L"mock all");
  EXPECT_EQ(controller().state().columns, ColumnLayout());
  controller().LoadColumnSet(L"no such set");
  EXPECT_EQ(controller().state().columns, ColumnLayout());
  controller().RenameColumnSet({.from = L"narrow", .to = L"small"});
  controller().DeleteColumnSet(L"mock all");
  EXPECT_EQ(controller().state().column_sets,
            (snapshot::ColumnSets{{.name = L"small", .columns = narrow}}));
  EXPECT_EQ(settings().processes_view().column_sets, controller().state().column_sets);
}

TEST_F(ProcessesControllerTest, ARefusedColumnSetChangeSaysWhy) {
  using snapshot::ColumnSetRefusal;
  controller().Start();
  for (std::size_t i = 0; i < snapshot::kMostColumnSets; ++i) {
    EXPECT_EQ(controller().SaveColumnSet(std::format(L"mock {}", i)), ColumnSetRefusal::kNone);
  }
  const snapshot::ColumnSets full = controller().state().column_sets;
  ASSERT_EQ(full.size(), snapshot::kMostColumnSets);
  const int saves = settings().view_saves();
  EXPECT_EQ(controller().SaveColumnSet(L"one more"), ColumnSetRefusal::kTooMany);
  EXPECT_EQ(controller().RenameColumnSet({.from = L"mock 0", .to = L" MOCK 1 "}),
            ColumnSetRefusal::kNameTaken);
  EXPECT_EQ(controller().state().column_sets, full);
  EXPECT_EQ(settings().view_saves(), saves);
  // What a full list still takes: a set saved over, and a set's own name in another case.
  controller().SetColumns(ColumnLayout().WithShown({}));
  EXPECT_EQ(controller().SaveColumnSet(L"Mock 0"), ColumnSetRefusal::kNone);
  EXPECT_EQ(controller().state().column_sets.front().columns, ColumnLayout().WithShown({}));
  EXPECT_EQ(controller().RenameColumnSet({.from = L"mock 0", .to = L"Mock 0"}),
            ColumnSetRefusal::kNone);
  EXPECT_EQ(controller().state().column_sets.front().name, L"Mock 0");
  EXPECT_EQ(controller().SaveColumnSet(L"  "), ColumnSetRefusal::kNone) << "no name: nothing";
}

TEST_F(ProcessesControllerTest, UpdateIntervalRestartsTheTimerAndIsSaved) {
  controller().Start();
  constexpr std::chrono::seconds kFive{5};
  constexpr std::chrono::seconds kThree{3};
  EXPECT_TRUE(service().intervals().empty()) << "the program starts the timer";
  controller().SetInterval(kFive);
  ASSERT_EQ(service().intervals().size(), 1U);
  EXPECT_EQ(service().intervals().back(), kFive);
  EXPECT_EQ(settings().processes_view().interval, kFive);
  controller().SetInterval(kFive);
  controller().SetInterval(kThree);
  EXPECT_EQ(service().intervals().size(), 1U) << "the same one, and one not offered";
  EXPECT_EQ(service().arranging(), 0U);
}

// Show Lower Pane toggles and is saved; a view's command shows the pane with it, also saved. None
// rearranges the rows.
TEST_F(ProcessesControllerTest, TheLowerPaneAndItsViewAreSaved) {
  using services::LowerView;
  controller().Start();
  EXPECT_TRUE(controller().state().lower_pane) << "shown at first launch";
  EXPECT_EQ(controller().state().lower_view, LowerView::kHandles);
  controller().ShowLowerPane(LowerView::kHandles);
  EXPECT_TRUE(controller().state().lower_pane);
  controller().ToggleLowerPane();
  EXPECT_FALSE(controller().state().lower_pane);
  EXPECT_FALSE(settings().processes_view().lower_pane);
  controller().ShowLowerPane(LowerView::kModules);
  EXPECT_TRUE(controller().state().lower_pane);
  EXPECT_EQ(controller().state().lower_view, LowerView::kModules);
  EXPECT_TRUE(settings().processes_view().lower_pane);
  EXPECT_EQ(settings().processes_view().lower_view, LowerView::kModules);
  controller().ToggleLowerPane();
  EXPECT_EQ(controller().state().lower_view, LowerView::kModules) << "kept while hidden";
  EXPECT_EQ(service().arranging(), 0U);
}

// The rows on screen are checked while the .NET highlight is on, and a process found arranges the
// pair shown again, not busy, with the results; off, none is checked.
TEST_F(ProcessesControllerTest, TheRowsOnScreenAreCheckedForDotNetWhileItsHighlightIsOn) {
  controller().Start();
  ShowPair(Pair(1, {kMockProcess}));
  controller().ShowOnScreen({kMockProcess});
  ASSERT_EQ(dot_net().batches().size(), 1U);
  EXPECT_EQ(service().arranging(), 0U);
  dot_net().Answer(true);
  ASSERT_EQ(service().arranging(), 1U);
  EXPECT_FALSE(service().arranging_busy());
  const auto& request = service().requests().back();
  const Result<bool>* found = snapshot::FindDotNet(request.dot_net.get(), kMockProcess);
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(*found, Result<bool>(true));
  EXPECT_TRUE(service().CompleteArrange());
  static_cast<void>(dispatcher().Drain());

  snapshot::HighlightPalette palette = controller().state().highlights;
  palette.Switch(HighlightCategory::kDotNet, false);
  controller().SetHighlights(palette);
  EXPECT_TRUE(service().CompleteArrange());
  static_cast<void>(dispatcher().Drain());
  ShowPair(Pair(2, {kOtherProcess}));
  controller().ShowOnScreen({kOtherProcess});
  EXPECT_EQ(dot_net().batches().size(), 1U);

  palette.Switch(HighlightCategory::kDotNet, true);
  controller().SetVisible(false);
  controller().SetHighlights(palette);
  EXPECT_EQ(dot_net().batches().size(), 1U) << "the tab is hidden";
  controller().SetVisible(true);
  EXPECT_EQ(dot_net().batches().size(), 2U);
}

// The snapshot number is the one of the pair the list shows, frozen while paused.
TEST_F(ProcessesControllerTest, TheSnapshotNumberFollowsThePairShown) {
  constexpr std::uint64_t kFirst = 1;
  constexpr std::uint64_t kSecond = 2;
  controller().Start();
  ShowPair(Pair(kFirst, {kMockProcess}));
  EXPECT_EQ(controller().state().snapshot, kFirst);
  controller().TogglePause();
  service().Publish(Pair(kSecond, {kMockProcess}));
  dispatcher().Drain();
  EXPECT_EQ(controller().state().snapshot, kFirst);
  controller().TogglePause();
  EXPECT_TRUE(service().CompleteArrange());
  dispatcher().Drain();
  EXPECT_EQ(controller().state().snapshot, kSecond);
}

// The selection's handle count is the one in the pair the list shows.
TEST_F(ProcessesControllerTest, TheSelectedHandleCountFollowsThePair) {
  constexpr std::uint32_t kHandles = 42;
  controller().Start();
  history::Latest first = Pair(1, {kMockProcess});
  ShowPair(first);
  EXPECT_FALSE(controller().state().selected_handles) << "nothing selected";
  controller().Select(kMockProcess);
  EXPECT_FALSE(controller().state().selected_handles) << "the pair has no count";
  history::Latest second = Pair(2, {kMockProcess});
  auto processes = std::make_shared<snapshot::ProcessSnapshot>(*second.processes);
  processes->rows.front().handle_count = kHandles;
  second.processes = processes;
  ShowPair(second);
  EXPECT_EQ(controller().state().selected_handles, kHandles);
}

// Each pair is marked against the one shown before it; a choice on the pair shown keeps its marks,
// and a tab shown again has none.
TEST_F(ProcessesControllerTest, MarksAreAgainstThePairShownBefore) {
  controller().Start();
  const history::Latest first = Pair(1, {kMockProcess});
  const history::Latest second = Pair(2, {kOtherProcess});
  const history::Latest third = Pair(3, {kOtherProcess});
  ShowPair(first);
  EXPECT_EQ(service().requests().back().previous, nullptr) << "nothing is new at first";
  service().Publish(second);
  dispatcher().Drain();
  EXPECT_EQ(service().requests().back().previous, first.processes);
  // A choice drops that result before it shows: still against the pair shown.
  controller().ToggleHeatmap();
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_EQ(service().requests().back().previous, first.processes);
  service().CompleteArrange();
  dispatcher().Drain();
  controller().ToggleHeatmap();
  EXPECT_EQ(service().requests().back().processes, second.processes);
  EXPECT_EQ(service().requests().back().previous, first.processes) << "the marks stay";
  service().CompleteArrange();
  dispatcher().Drain();
  ShowPair(third);
  EXPECT_EQ(service().requests().back().previous, second.processes);

  controller().SetVisible(false);
  service().Publish(Pair(4, {kMockProcess}));
  dispatcher().Drain();
  controller().SetVisible(true);
  EXPECT_EQ(service().requests().back().previous, nullptr);
}

// A pair that waits for the arrangement of the one before it is marked against that one: a process
// is new, or stays exiting, for one update.
TEST_F(ProcessesControllerTest, AQueuedPairIsMarkedAgainstTheOneArrangedBeforeIt) {
  controller().Start();
  const history::Latest first = Pair(1, {kMockProcess});
  const history::Latest second = Pair(2, {kOtherProcess});
  ShowPair(first);
  service().Publish(second);
  dispatcher().Drain();
  service().Publish(Pair(3, {kOtherProcess}));
  dispatcher().Drain();
  ASSERT_EQ(service().arranging(), 1U) << "the third pair waits";
  service().CompleteArrange();
  dispatcher().Drain();
  ASSERT_EQ(service().requests().size(), 3U);
  EXPECT_EQ(view().shown().back()->processes, second.processes);
  EXPECT_EQ(service().requests().back().previous, second.processes);
}

// An arrangement that spans the hide and the show of the tab: its rows are not shown, and the pair
// after it is not marked against them.
TEST_F(ProcessesControllerTest, ATabShownAgainDuringAnArrangementMarksNothing) {
  controller().Start();
  ShowPair(Pair(1, {kMockProcess}));
  service().Publish(Pair(2, {kMockProcess}));
  dispatcher().Drain();
  controller().SetVisible(false);
  const history::Latest newest = Pair(3, {kOtherProcess});
  service().Publish(newest);
  dispatcher().Drain();
  controller().SetVisible(true);
  ASSERT_EQ(service().arranging(), 1U) << "the newest pair waits";
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_EQ(view().shown().size(), 1U);
  ASSERT_EQ(service().requests().size(), 3U);
  EXPECT_EQ(service().requests().back().processes, newest.processes);
  EXPECT_EQ(service().requests().back().previous, nullptr);
}

TEST_F(ProcessesControllerTest, TheFiguresFollowThePairAndFreezeWhilePaused) {
  constexpr double kCpu = 8.5;
  constexpr double kCommit = 41.0;
  constexpr std::uint64_t kLimit = 200;
  const auto with = [](std::uint64_t ticks, const snapshot::SystemSnapshot& system) {
    history::Latest pair = Pair(ticks);
    pair.system = std::make_shared<const snapshot::SystemSnapshot>(system);
    return pair;
  };
  controller().Start();
  EXPECT_EQ(controller().state().cpu, SystemFigure{});
  snapshot::SystemSnapshot system;
  ShowPair(with(1, system));
  EXPECT_EQ(controller().state().cpu, SystemFigure{}) << "unknown in the first snapshot";
  EXPECT_EQ(controller().state().commit, SystemFigure{}) << "no limit read";
  system.cpu = snapshot::CpuUsage{
      .total_percent = kCpu, .kernel_percent = 0, .interrupt_percent = std::nullopt};
  system.memory = native::PerformanceCounters{
      .commit_total = 2 * static_cast<std::uint64_t>(kCommit), .commit_limit = kLimit};
  ShowPair(with(2, system));
  EXPECT_EQ(controller().state().cpu.percent, kCpu);
  EXPECT_EQ(controller().state().commit.percent, kCommit);

  controller().TogglePause();
  snapshot::SystemSnapshot failed;
  failed.times = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock times"));
  failed.memory = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock memory"));
  service().Publish(with(3, failed));
  dispatcher().Drain();
  EXPECT_EQ(controller().state().cpu.percent, kCpu) << "frozen";
  controller().SetVisible(false);
  controller().TogglePause();
  EXPECT_FALSE(controller().state().cpu.percent) << "a hidden tab still has the figures";
  EXPECT_NE(controller().state().cpu.error.find(L"mock times"), std::wstring::npos);
  EXPECT_NE(controller().state().commit.error.find(L"mock memory"), std::wstring::npos);
}

TEST_F(ProcessesControllerTest, TheHeaderTotalsFollowThePairAndFreezeWhilePaused) {
  constexpr std::uint64_t kInstalled = 1000;
  constexpr std::uint64_t kAvailable = 590;
  constexpr double kInUse = 41.0;
  constexpr double kDisk = 7.5;
  constexpr std::uint64_t kRate = 400'000;
  const auto with = [](std::uint64_t ticks, const snapshot::SystemSnapshot& system) {
    history::Latest pair = Pair(ticks);
    pair.system = std::make_shared<const snapshot::SystemSnapshot>(system);
    return pair;
  };
  controller().Start();
  snapshot::SystemSnapshot system;
  ShowPair(with(1, system));
  EXPECT_EQ(controller().state().memory, SystemFigure{}) << "no physical memory read";
  EXPECT_EQ(controller().state().disk, SystemFigure{}) << "unknown in the first snapshot";
  EXPECT_EQ(controller().state().network, SystemRate{});
  system.memory =
      native::PerformanceCounters{.physical_total = kInstalled, .physical_available = kAvailable};
  system.disk_active_percent = kDisk;
  system.network_bytes_per_second = kRate;
  ShowPair(with(2, system));
  EXPECT_DOUBLE_EQ(controller().state().memory.percent.value_or(-1), kInUse);
  EXPECT_EQ(controller().state().disk.percent, kDisk);
  EXPECT_EQ(controller().state().network.bytes_per_second, kRate);

  controller().TogglePause();
  snapshot::SystemSnapshot failed;
  failed.memory = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock memory"));
  failed.disks = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock disks"));
  failed.adapters = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock adapters"));
  service().Publish(with(3, failed));
  dispatcher().Drain();
  EXPECT_DOUBLE_EQ(controller().state().memory.percent.value_or(-1), kInUse) << "frozen";
  EXPECT_EQ(controller().state().disk.percent, kDisk) << "frozen";
  EXPECT_EQ(controller().state().network.bytes_per_second, kRate) << "frozen";
  controller().TogglePause();
  service().CompleteArrange();
  dispatcher().Drain();
  EXPECT_FALSE(controller().state().memory.percent);
  EXPECT_NE(controller().state().memory.error.find(L"mock memory"), std::wstring::npos);
  EXPECT_FALSE(controller().state().disk.percent);
  EXPECT_NE(controller().state().disk.error.find(L"mock disks"), std::wstring::npos);
  EXPECT_FALSE(controller().state().network.bytes_per_second);
  EXPECT_NE(controller().state().network.error.find(L"mock adapters"), std::wstring::npos);
}

}  // namespace
}  // namespace qi::controllers
