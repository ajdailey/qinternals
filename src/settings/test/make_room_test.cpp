// What a save leaves out of settings that are too many for a file.

#include "make_room.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <format>
#include <string>
#include <string_view>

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

TEST(MakeRoomTest, AFullFamilyGivesWayToTheOtherKeysRead) {
  SettingsValues values = Keys(std::wstring(kProcessesHighlightKey) + L".mock", kMostSettingsKeys);
  values.emplace(kThemeKey, L"dark");
  values.emplace(kLogFileKey, L"true");
  const SettingsValues kept = MakeRoom(values);
  EXPECT_EQ(kept.size(), kMostSettingsKeys);
  EXPECT_TRUE(kept.contains(kThemeKey));
  EXPECT_TRUE(kept.contains(kLogFileKey));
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
