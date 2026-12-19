// The Network tab's choices in qinternals.conf: the defaults with no key, each choice read back,
// an unknown column and a bad sort left out, and the default layout and key order saved as no key.

#include "network_view_setting.h"

#include <gtest/gtest.h>

#include <optional>
#include <vector>

#include "qi/services/network_choices.h"
#include "qi/settings/settings.h"
#include "qi/snapshot/network_columns.h"

namespace qi::services::detail {
namespace {

using snapshot::NetworkColumn;
using snapshot::NetworkLayout;

TEST(NetworkViewSettingTest, NoKeyIsTheDefaults) {
  EXPECT_EQ(NetworkViewOf(settings::Settings()), NetworkViewChoice());
}

TEST(NetworkViewSettingTest, EachChoiceReadsBack) {
  const NetworkLayout columns =
      NetworkLayout().WithShown(std::vector{NetworkColumn::kCreated, NetworkColumn::kSendRate});
  const NetworkOrder order{.column = NetworkColumn::kSendRate, .descending = true};
  const settings::Settings saved =
      WithNetworkColumns(WithResolve(settings::Settings(), false), columns, order);
  const NetworkViewChoice read = NetworkViewOf(saved);
  EXPECT_FALSE(read.resolve);
  EXPECT_EQ(read.columns, columns);
  EXPECT_EQ(read.order, order);
  EXPECT_TRUE(NetworkViewOf(WithResolve(saved, true)).resolve);
}

TEST(NetworkViewSettingTest, TheDefaultsAreSavedAsNoKey) {
  const settings::Settings saved = WithNetworkColumns(
      settings::Settings(), NetworkLayout().WithShown(std::vector{NetworkColumn::kCreated}),
      NetworkOrder{.column = NetworkColumn::kPid});
  const settings::Settings cleared = WithNetworkColumns(saved, NetworkLayout(), std::nullopt);
  EXPECT_FALSE(cleared.Value(settings::kNetworkColumnsKey).has_value());
  EXPECT_FALSE(cleared.Value(settings::kNetworkOrderKey).has_value());
}

TEST(NetworkViewSettingTest, AnUnknownColumnAndABadSortAreLeftOut) {
  const settings::Settings settings =
      settings::Settings()
          .WithValue(settings::kNetworkColumnsKey, L"pid:70,mock_column:90,created:x,state:80")
          .WithValue(settings::kNetworkOrderKey, L"pid.sideways")
          .WithValue(settings::kNetworkResolveKey, L"mock");
  const NetworkViewChoice read = NetworkViewOf(settings);
  EXPECT_EQ(read.columns, NetworkLayout(std::vector<snapshot::ShownNetworkColumn>{
                              {.column = NetworkColumn::kPid, .width = 70},
                              {.column = NetworkColumn::kState, .width = 80}}));
  EXPECT_FALSE(read.order.has_value());
  EXPECT_TRUE(read.resolve) << "an unknown value reads as the default";
}

}  // namespace
}  // namespace qi::services::detail
