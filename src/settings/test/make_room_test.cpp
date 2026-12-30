// What a save leaves out of settings that are too many for a file.

#include "make_room.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/settings/settings.h"
#include "qi/settings/settings_file.h"

namespace qi::settings::detail {
namespace {

// `count` keys, <prefix>0000 and on.
[[nodiscard]] SettingsValues Keys(std::wstring_view prefix, std::size_t count) {
  SettingsValues values;
  for (std::size_t i = 0; i < count; ++i) {
    values.emplace(std::format(L"{}{:04}", prefix, i), L"");
  }
  return values;
}

TEST(MakeRoomTest, SettingsThatFitStay) {
  const SettingsValues most = Keys(L"mock.", kMostSettingsKeys);
  EXPECT_EQ(MakeRoom(most), most);
}

// Keys QInternals reads are saved in a file that was full of others, whatever their order.
TEST(MakeRoomTest, KeysThatAreNotReadGoFirst) {
  for (const std::wstring_view prefix : {L"a.", L"zz."}) {
    SettingsValues values = Keys(prefix, kMostSettingsKeys);
    values.emplace(kThemeKey, L"dark");
    values.emplace(std::wstring(kProcessesColumnSetsKey) + L".0", L"pid:60 Mock set");
    const SettingsValues kept = MakeRoom(values);
    EXPECT_EQ(kept.size(), kMostSettingsKeys);
    EXPECT_TRUE(kept.contains(kThemeKey));
    EXPECT_TRUE(kept.contains(std::wstring(kProcessesColumnSetsKey) + L".0"));
    EXPECT_FALSE(kept.contains(std::format(L"{}{:04}", prefix, kMostSettingsKeys - 1)));
    EXPECT_TRUE(SerializeSettings(kept));
  }
}

// Names under a family that this version does not write are unread, wherever they sort: they go,
// and the choices beside them stay.
TEST(MakeRoomTest, JunkUnderAFamilyDoesNotPushOutAChoice) {
  const std::wstring highlight(kProcessesHighlightKey);
  const std::wstring sets(kProcessesColumnSetsKey);
  const SettingsValues choices{{std::wstring(kThemeKey), L"dark"},
                               {highlight + L".new", L"false"},
                               {highlight + L".own.dark", L"#123456"},
                               {sets + L".0", L"pid:60 Mock set"},
                               {sets + L".19", L"pid:60 Mock last"}};
  for (const std::wstring& junk :
       {highlight + L".-", highlight + L".zz", highlight + L".new.", highlight + L".new.dark.",
        sets + L".-", sets + L".00", sets + L".2"}) {
    SettingsValues values = Keys(junk, kMostSettingsKeys);
    values.insert(choices.begin(), choices.end());
    const SettingsValues kept = MakeRoom(values);
    EXPECT_EQ(kept.size(), kMostSettingsKeys);
    for (const auto& [key, value] : choices) {
      EXPECT_TRUE(kept.contains(key)) << junk << ": " << key;
    }
  }
}

// A key that is read holds a value longer than any this version writes: it goes last, so the save
// succeeds and the choices stay.
TEST(MakeRoomTest, AnOverlongValueOfAKeyThatIsReadGoes) {
  for (const std::wstring& key : {std::wstring(kSymbolCacheKey), std::wstring(kNetworkOrderKey),
                                  std::wstring(kProcessesHighlightKey) + L".new"}) {
    const SettingsValues choices{{std::wstring(kLogFileKey), L"true"},
                                 {std::wstring(kSymbolServerKey), L"https://mock-host/symbols"},
                                 {std::wstring(kThemeKey), L"dark"}};
    SettingsValues values = choices;
    values.emplace(key, std::wstring(kSettingsFileCap, L'x'));
    values.emplace(L"mock.a", L"small");
    const SettingsValues kept = MakeRoom(values);
    EXPECT_EQ(kept, choices) << key;
    EXPECT_TRUE(SerializeSettings(kept));
  }
}

// The list ends at the first missing number, so the sets after an overlong one keep theirs.
TEST(MakeRoomTest, TheColumnSetsAfterAnOverlongOneStay) {
  const std::wstring sets(kProcessesColumnSetsKey);
  const SettingsValues kept = MakeRoom({{std::wstring(kThemeKey), L"dark"},
                                        {sets + L".0", std::wstring(kSettingsFileCap, L'x')},
                                        {sets + L".1", L"pid:60 Mock one"},
                                        {sets + L".2", L"pid:60 Mock two"}});
  const auto file = SerializeSettings(kept);
  ASSERT_TRUE(file);
  const auto read = ParseSettings(*file);
  ASSERT_TRUE(read);
  EXPECT_EQ(Settings(*read).List(kProcessesColumnSetsKey),
            (std::vector<std::wstring>{L"", L"pid:60 Mock one", L"pid:60 Mock two"}));
}

// The largest settings that are read, in the characters with the most bytes, fit a file.
TEST(MakeRoomTest, EveryKeyThatIsReadAtItsLongestFits) {
  SettingsValues values;
  const auto add = [&values](std::wstring key) {
    const std::size_t longest = LongestValueOf(key).value_or(0);
    EXPECT_NE(longest, 0U) << key;
    values.emplace(std::move(key), std::wstring(longest, L'\u4E2D'));
  };
  for (const std::wstring_view key :
       {kLogFileKey, kThemeKey, kSymbolServerKey, kSymbolCacheKey, kSignaturesVerifyKey,
        kSignaturesOnlineKey, kProcessesOrderKey, kProcessesPseudoRowsKey, kProcessesColumnsKey,
        kProcessesHeatmapKey, kProcessesIntervalKey, kProcessesLowerPaneKey, kProcessesLowerViewKey,
        kNetworkResolveKey, kNetworkColumnsKey, kNetworkOrderKey}) {
    add(std::wstring(key));
  }
  for (std::size_t i = 0; i < kMostColumnSetKeys; ++i) {
    add(std::format(L"{}.{}", kProcessesColumnSetsKey, i));
  }
  for (const std::wstring_view name : kHighlightNames) {
    add(std::format(L"{}.{}", kProcessesHighlightKey, name));
    add(std::format(L"{}.{}.{}", kProcessesHighlightKey, name, kLightColor));
    add(std::format(L"{}.{}.{}", kProcessesHighlightKey, name, kDarkColor));
  }
  EXPECT_TRUE(SerializeSettings(values));
  EXPECT_EQ(MakeRoom(values), values);
}

// The bytes count as they are written: e acute is two.
TEST(MakeRoomTest, AFileOverItsSizeLosesKeysToo) {
  SettingsValues values{{L"mock.a", std::wstring(kSettingsFileCap / 2, L'\u00E9')},
                        {L"mock.b", L"small"},
                        {std::wstring(kThemeKey), L"dark"}};
  EXPECT_FALSE(SerializeSettings(values));
  const SettingsValues kept = MakeRoom(values);
  EXPECT_EQ(kept, (SettingsValues{{std::wstring(kThemeKey), L"dark"}}));
}

}  // namespace
}  // namespace qi::settings::detail
