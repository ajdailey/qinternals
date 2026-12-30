// Every key the services write is one settings::LongestValueOf knows, with a value no longer than
// it says: a save that needs room leaves out any other key first.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <format>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "network_view_setting.h"
#include "processes_view_setting.h"
#include "qi/services/network_choices.h"
#include "qi/services/settings_service.h"
#include "qi/services/symbol_service.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"
#include "qi/settings/settings_file.h"
#include "qi/settings/store.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_choice.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/highlight.h"
#include "qi/snapshot/network_columns.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "shell_services_fixture.h"

namespace qi::services {
namespace {

using settings::Settings;

// Each key is known, and its value is not too long.
void ExpectKnown(const Settings& settings) {
  for (const auto& [key, value] : settings.values()) {
    const std::optional<std::size_t> longest = settings::LongestValueOf(key);
    EXPECT_TRUE(longest && value.size() <= *longest) << key << ": " << value.size();
  }
}

// Every column, at the widest.
template <typename Layout, std::size_t kCount>
[[nodiscard]] Layout Widest() {
  using Column = typename Layout::ColumnId;
  std::vector<snapshot::ShownColumnOf<Column>> columns;
  columns.reserve(kCount);
  for (std::size_t i = 0; i < kCount; ++i) {
    columns.push_back({.column = static_cast<Column>(i), .width = snapshot::kWidestColumn});
  }
  return Layout(columns);
}

TEST(SettingKeysTest, TheViewsKeysAreKnown) {
  const auto columns = Widest<snapshot::ColumnLayout, snapshot::kProcessColumnCount>();
  ProcessesViewChoice choice;
  choice.columns = columns;
  for (std::size_t i = 0; i < snapshot::kMostColumnSets; ++i) {
    choice.column_sets.push_back(
        {.name = std::format(L"{:x<{}}", i, snapshot::kLongestSetName), .columns = columns});
  }
  const snapshot::HighlightPalette defaults;
  for (const snapshot::HighlightCategory category : snapshot::kHighlightCategories) {
    choice.highlights.Switch(category, !defaults.on(category));
    choice.highlights.SetColor(category, false, defaults.color(category, false) ^ 1U);
    choice.highlights.SetColor(category, true, defaults.color(category, true) ^ 1U);
  }
  const Settings saved = detail::WithNetworkColumns(
      detail::WithResolve(detail::WithProcessesView(Settings(), choice), false),
      Widest<snapshot::NetworkLayout, snapshot::kNetworkColumnCount>(),
      NetworkOrder{.column = snapshot::NetworkColumn::kPacketsReceived, .descending = true});
  // The Processes tab's 7 keys, its sets, 3 for each category, and the Network tab's 3.
  constexpr std::size_t kKeys =
      7 + snapshot::kMostColumnSets + (3 * snapshot::kHighlightCategories.size()) + 3;
  EXPECT_EQ(saved.values().size(), kKeys);
  ExpectKnown(saved);
}

// The shell services' own: the theme, the log file, the symbols and the signature checks.
TEST(SettingKeysTest, TheOptionsKeysAreKnown) {
  Harness harness;
  const ShellServices& services = harness.services();
  services.settings->SaveTheme(ThemeChoice::kDark);
  services.settings->SaveSignatureOptions({.verify = true, .online = false});
  services.symbols->Apply({.server = L"https://mock-host/symbols", .cache = L"C:\\Mock Symbols"});
  // The keys of the last two choices tell that all are written.
  EXPECT_TRUE(harness.SettingsReach([](const Settings& s) {
    return s.Value(settings::kThemeKey) && s.Value(settings::kSignaturesOnlineKey) &&
           s.Value(settings::kSymbolCacheKey);
  }));
  const Settings saved = harness.SettingsNow().WithLogFile(true);
  constexpr std::size_t kKeys = 6;
  EXPECT_EQ(saved.values().size(), kKeys);
  ExpectKnown(saved);
}

// A file of 1 MiB whose first column set is too long: a change of the theme is saved without it,
// and the next start shows the user's two sets.
TEST(SettingKeysTest, AnOverlongColumnSetTakesNoOtherWithIt) {
  const test_support::ScopedTempDir folder;
  const std::string set = "processes.column_sets.";
  const std::string others = std::format("\n{0}1=pid:60 Mock one\n{0}2=pid:60 Mock two\n", set);
  const std::string first = set + "0=pid:60 ";
  std::ofstream(folder.path() / L"qinternals.conf", std::ios::binary)
      << first << std::string(settings::kSettingsFileCap - first.size() - others.size(), 'x')
      << others;
  const settings::PortableLocation location(folder.path().wstring());
  test_support::RecordingLogSink log;
  settings::SettingsStore store(location, log);
  ASSERT_TRUE(store.Save(store.Load().WithTheme(settings::ThemeSetting::kDark)));
  const Settings saved = settings::SettingsStore(location, log).Load();
  EXPECT_EQ(saved.theme(), settings::ThemeSetting::kDark);
  const snapshot::ColumnSets sets = detail::ProcessesViewOf(saved).column_sets;
  ASSERT_EQ(sets.size(), 2U);
  EXPECT_EQ(sets.front().name, L"Mock one");
  EXPECT_EQ(sets.back().name, L"Mock two");
}

}  // namespace
}  // namespace qi::services
