// The Processes tab's choices through the settings value and the settings file: every order, the
// columns, the column sets, the highlights, the heatmap, the interval and the lower pane, and what
// an unreadable value gives.

#include "processes_view_setting.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "qi/services/settings_service.h"
#include "qi/settings/settings.h"
#include "qi/settings/settings_file.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/highlight.h"

namespace qi::services::detail {
namespace {

using settings::Settings;
using snapshot::ColumnLayout;
using snapshot::HighlightCategory;
using snapshot::ProcessColumn;
using snapshot::ProcessLayout;
using snapshot::ShownColumn;
using snapshot::SortDirection;

// `choice` written to a file's bytes and read back.
[[nodiscard]] ProcessesViewChoice ReadBack(const ProcessesViewChoice& choice) {
  const auto bytes = settings::SerializeSettings(WithProcessesView(Settings(), choice).values());
  const auto parsed = bytes ? settings::ParseSettings(*bytes) : settings::ParseSettings({});
  if (!bytes || !parsed) {
    ADD_FAILURE() << "the file was refused";
    return {};
  }
  return ProcessesViewOf(Settings(*parsed));
}

TEST(ProcessesViewSettingTest, EveryOrderReadsBack) {
  EXPECT_EQ(ProcessesViewOf(Settings()), ProcessesViewChoice{});
  EXPECT_EQ(ReadBack({}), ProcessesViewChoice{});
  for (std::size_t column = 0; column < snapshot::kProcessColumnCount; ++column) {
    for (const SortDirection direction : {SortDirection::kAscending, SortDirection::kDescending}) {
      ProcessesViewChoice choice;
      choice.order = {.layout = ProcessLayout::kFlat,
                      .column = static_cast<ProcessColumn>(column),
                      .direction = direction};
      choice.show_pseudo_rows = direction == SortDirection::kAscending;
      EXPECT_EQ(ReadBack(choice), choice) << "column " << column;
    }
  }
  const Settings dark = Settings().WithTheme(settings::ThemeSetting::kDark);
  EXPECT_EQ(WithProcessesView(dark, {}).theme(), settings::ThemeSetting::kDark)
      << "the other keys stay";
}

// The default layout writes no key, so the defaults of a later build reach it; another one does,
// and going back removes it.
TEST(ProcessesViewSettingTest, TheDefaultLayoutHasNoKey) {
  EXPECT_FALSE(WithProcessesView(Settings(), {}).Value(settings::kProcessesColumnsKey));
  ProcessesViewChoice choice;
  choice.columns = ColumnLayout().WithShown(std::vector{ProcessColumn::kCompany});
  const Settings chosen = WithProcessesView(Settings(), choice);
  EXPECT_TRUE(chosen.Value(settings::kProcessesColumnsKey));
  EXPECT_FALSE(WithProcessesView(chosen, {}).Value(settings::kProcessesColumnsKey));
}

// Memory % and Network are saved by name, and a file without the key reads the default layout,
// both of them in it.
TEST(ProcessesViewSettingTest, MemoryPercentAndNetworkReadBackByName) {
  const ColumnLayout read = ProcessesViewOf(Settings()).columns;
  EXPECT_EQ(read, ColumnLayout());
  EXPECT_EQ(read.columns().size(), snapshot::kDefaultColumnCount);
  EXPECT_TRUE(read.Shows(ProcessColumn::kMemoryPercent) && read.Shows(ProcessColumn::kNetwork));
  ProcessesViewChoice choice;
  choice.columns =
      ColumnLayout().WithShown(std::vector{ProcessColumn::kNetwork, ProcessColumn::kMemoryPercent});
  choice.order = {.layout = ProcessLayout::kFlat,
                  .column = ProcessColumn::kNetwork,
                  .direction = SortDirection::kDescending};
  const Settings saved = WithProcessesView(Settings(), choice);
  EXPECT_EQ(saved.Value(settings::kProcessesColumnsKey).value_or(L"").find(L"name:"), 0U);
  EXPECT_NE(saved.Value(settings::kProcessesColumnsKey).value_or(L"").find(L"memory_percent:"),
            std::wstring::npos);
  EXPECT_NE(saved.Value(settings::kProcessesColumnsKey).value_or(L"").find(L"network:"),
            std::wstring::npos);
  EXPECT_EQ(saved.Value(settings::kProcessesOrderKey).value_or(L""), L"network.desc");
  EXPECT_EQ(ReadBack(choice), choice);
}

// A layout saved before the Disk column existed keeps its columns and widths, without Disk; a file
// without the key reads the default layout, with it.
TEST(ProcessesViewSettingTest, ALayoutSavedBeforeTheDiskColumnStaysAsSaved) {
  constexpr int kIoWidth = 115;
  const Settings before =
      Settings().WithValue(settings::kProcessesColumnsKey, L"name:260,io:115,network:150");
  const ColumnLayout read = ProcessesViewOf(before).columns;
  ASSERT_EQ(read.columns().size(), 3U);
  EXPECT_EQ(read.columns().at(1), (ShownColumn{.column = ProcessColumn::kIo, .width = kIoWidth}));
  EXPECT_FALSE(read.Shows(ProcessColumn::kDisk));
  EXPECT_TRUE(ProcessesViewOf(Settings()).columns.Shows(ProcessColumn::kDisk));
  ProcessesViewChoice choice;
  choice.columns = read.WithShown(std::vector{ProcessColumn::kIo, ProcessColumn::kDisk});
  const Settings with_disk = WithProcessesView(before, choice);
  EXPECT_NE(with_disk.Value(settings::kProcessesColumnsKey).value_or(L"").find(L"disk:"),
            std::wstring::npos);
}

TEST(ProcessesViewSettingTest, TheColumnsAndHighlightsReadBack) {
  constexpr int kWidth = 123;
  constexpr snapshot::Rgb kLight = 0x00AB01;
  constexpr snapshot::Rgb kDark = 0xFFFFFF;
  std::vector<ShownColumn> every;
  for (std::size_t column = snapshot::kProcessColumnCount; column > 0; --column) {
    every.push_back({.column = static_cast<ProcessColumn>(column - 1),
                     .width = kWidth + static_cast<int>(column)});
  }
  ProcessesViewChoice choice;
  choice.columns = ColumnLayout(every);
  choice.column_sets = {{.name = L"Mock set, two: words", .columns = ColumnLayout(every)},
                        {.name = L"plain", .columns = ColumnLayout()}};
  choice.highlights.Switch(HighlightCategory::kJob, false);
  choice.highlights.SetColor(HighlightCategory::kOwn, false, kLight);
  choice.highlights.SetColor(HighlightCategory::kExiting, true, kDark);
  choice.heatmap = true;
  choice.lower_pane = false;
  choice.lower_view = LowerView::kModules;
  for (const std::chrono::milliseconds interval : kUpdateIntervals) {
    choice.interval = interval;
    EXPECT_EQ(ReadBack(choice), choice) << interval.count();
  }
  const Settings saved = WithProcessesView(Settings(), choice);
  EXPECT_EQ(saved.Value(L"processes.highlight.own.light"), L"#00ab01");
  // A set taken away leaves no key.
  choice.column_sets.pop_back();
  EXPECT_EQ(WithProcessesView(saved, choice).List(L"processes.column_sets").size(), 1U);
}

// A set without a value, as a save leaves one too long for the file: the others are shown, and the
// next save numbers them anew.
TEST(ProcessesViewSettingTest, ASetWithoutAValueIsNotShown) {
  const ProcessesViewChoice choice =
      ProcessesViewOf(Settings()
                          .WithValue(L"processes.column_sets.0", L"")
                          .WithValue(L"processes.column_sets.1", L"pid:60 Mock one")
                          .WithValue(L"processes.column_sets.2", L"pid:60 Mock two"));
  ASSERT_EQ(choice.column_sets.size(), 2U);
  EXPECT_EQ(choice.column_sets.front().name, L"Mock one");
  EXPECT_EQ(choice.column_sets.back().name, L"Mock two");
  EXPECT_EQ(WithProcessesView(Settings(), choice).List(L"processes.column_sets").size(), 2U);
}

// The names the file holds: another order of the categories must not change them.
TEST(ProcessesViewSettingTest, EachCategoryHasItsName) {
  constexpr std::uint32_t kColor = 0x123456;
  for (const auto& [category, name] : {std::pair(HighlightCategory::kExiting, L"exiting"),
                                       {HighlightCategory::kNew, L"new"},
                                       {HighlightCategory::kSuspended, L"suspended"},
                                       {HighlightCategory::kProtected, L"protected"},
                                       {HighlightCategory::kPacked, L"packed"},
                                       {HighlightCategory::kPackaged, L"packaged"},
                                       {HighlightCategory::kJob, L"job"},
                                       {HighlightCategory::kService, L"service"},
                                       {HighlightCategory::kDotNet, L"dotnet"},
                                       {HighlightCategory::kOwn, L"own"}}) {
    ProcessesViewChoice choice;
    choice.highlights.SetColor(category, false, kColor);
    EXPECT_EQ(WithProcessesView(Settings(), choice)
                  .Value(std::format(L"processes.highlight.{}.light", name)),
              L"#123456");
  }
}

// Only a switch or a color that differs from its default has a key, so a later version's default
// reaches a user who never changed it; a key at the default goes at the next save.
TEST(ProcessesViewSettingTest, AHighlightAtItsDefaultHasNoKey) {
  constexpr snapshot::Rgb kChosen = 0x123456;
  const auto highlight_keys = [](const Settings& settings) {
    std::vector<std::wstring> keys;
    for (const auto& [key, value] : settings.values()) {
      if (key.starts_with(L"processes.highlight.")) {
        keys.push_back(key);
      }
    }
    return keys;
  };
  Settings explicit_defaults;
  const snapshot::HighlightPalette defaults;
  for (const HighlightCategory category : snapshot::kHighlightCategories) {
    ProcessesViewChoice changed;
    changed.highlights.Switch(category, !defaults.on(category));
    changed.highlights.SetColor(category, true, kChosen);
    const Settings saved = WithProcessesView(Settings(), changed);
    EXPECT_EQ(highlight_keys(saved).size(), 2U) << static_cast<int>(category);
    EXPECT_EQ(ProcessesViewOf(saved), changed);
    for (const std::wstring& key : highlight_keys(saved)) {
      const bool color = key.ends_with(L".dark");
      explicit_defaults = explicit_defaults.WithValue(
          key, color                   ? std::format(L"#{:06x}", defaults.color(category, true))
               : defaults.on(category) ? std::wstring(L"true")
                                       : std::wstring(L"false"));
    }
  }
  EXPECT_EQ(ProcessesViewOf(explicit_defaults), ProcessesViewChoice{});
  EXPECT_EQ(highlight_keys(WithProcessesView(explicit_defaults, {})), std::vector<std::wstring>{});
}

TEST(ProcessesViewSettingTest, AnUnreadableValueReadsAsTheDefault) {
  const auto with = [](std::wstring_view key, std::wstring_view value) {
    return ProcessesViewOf(Settings().WithValue(key, value));
  };
  for (const wchar_t* bad : {L"", L"cpu", L"Cpu.asc", L"cpu.up", L"later.asc"}) {
    EXPECT_EQ(with(L"processes.order", bad), ProcessesViewChoice{}) << std::wstring(bad);
  }
  for (const wchar_t* bad : {L"", L"nosuch:10", L"cpu", L"cpu:x", L"cpu:-5", L",,:"}) {
    EXPECT_EQ(with(L"processes.columns", bad), ProcessesViewChoice{}) << std::wstring(bad);
  }
  EXPECT_EQ(
      with(L"processes.columns", L"later:10,pid:99999999,pid:70").columns.columns(),
      (std::vector<ShownColumn>{{.column = ProcessColumn::kName, .width = 260},
                                {.column = ProcessColumn::kPid, .width = snapshot::kWidestColumn}}))
      << "what it can read of a later version's list";
  EXPECT_EQ(with(L"processes.columns", L"name:5,pid:0").columns.columns(),
            (std::vector<ShownColumn>{
                {.column = ProcessColumn::kName, .width = snapshot::kNarrowestColumn},
                {.column = ProcessColumn::kPid, .width = snapshot::kNarrowestColumn}}))
      << "under the narrowest";
  for (const wchar_t* bad : {L"pid:60", L"pid:60  ", L"nosuch:1 name"}) {
    EXPECT_TRUE(with(L"processes.column_sets.0", bad).column_sets.empty()) << std::wstring(bad);
  }
  for (const wchar_t* bad : {L"", L"red", L"#12345", L"#12345g", L"1234567", L"#-12345"}) {
    EXPECT_EQ(with(L"processes.highlight.new.light", bad), ProcessesViewChoice{})
        << std::wstring(bad);
  }
  EXPECT_EQ(with(L"processes.highlight.new", L"no"), ProcessesViewChoice{});
  EXPECT_EQ(with(L"processes.pseudo_rows", L"no"), ProcessesViewChoice{});
  EXPECT_EQ(with(L"processes.heatmap", L"yes"), ProcessesViewChoice{});
  EXPECT_EQ(with(L"processes.lower_pane", L"no"), ProcessesViewChoice{});
  EXPECT_EQ(with(L"processes.lower_view", L"threads"), ProcessesViewChoice{});
  for (const wchar_t* bad : {L"", L"0", L"250", L"1000ms"}) {
    EXPECT_EQ(with(L"processes.interval_ms", bad), ProcessesViewChoice{}) << std::wstring(bad);
  }
}

}  // namespace
}  // namespace qi::services::detail
