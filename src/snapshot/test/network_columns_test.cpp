#include "qi/snapshot/network_columns.h"

#include <gtest/gtest.h>

#include <vector>

namespace qi::snapshot {
namespace {

[[nodiscard]] std::vector<NetworkColumn> ColumnsOf(const NetworkLayout& layout) {
  std::vector<NetworkColumn> columns;
  for (const ShownNetworkColumn& shown : layout.columns()) {
    columns.push_back(shown.column);
  }
  return columns;
}

TEST(NetworkLayoutTest, TheDefaultsAreProcessThroughReceived) {
  EXPECT_EQ(ColumnsOf(NetworkLayout()),
            (std::vector{NetworkColumn::kProcess, NetworkColumn::kPid, NetworkColumn::kService,
                         NetworkColumn::kProtocol, NetworkColumn::kLocal, NetworkColumn::kRemote,
                         NetworkColumn::kState, NetworkColumn::kSent, NetworkColumn::kReceived}));
}

TEST(NetworkLayoutTest, ChosenColumnsJoinAtTheEndAndTheProcessColumnStays) {
  const NetworkLayout narrow = NetworkLayout().WithShown(std::vector{NetworkColumn::kState});
  EXPECT_EQ(ColumnsOf(narrow), (std::vector{NetworkColumn::kProcess, NetworkColumn::kState}));
  const NetworkLayout wide =
      narrow.WithShown(std::vector{NetworkColumn::kCreated, NetworkColumn::kState});
  EXPECT_EQ(ColumnsOf(wide),
            (std::vector{NetworkColumn::kProcess, NetworkColumn::kState, NetworkColumn::kCreated}));
  EXPECT_TRUE(wide.Shows(NetworkColumn::kCreated));
  EXPECT_FALSE(wide.Shows(NetworkColumn::kSent));
}

TEST(NetworkLayoutTest, RepeatsGoAndWidthsAreHeld) {
  const std::vector<ShownNetworkColumn> given{{.column = NetworkColumn::kPid, .width = 1},
                                              {.column = NetworkColumn::kPid, .width = 70},
                                              {.column = NetworkColumn::kRemote, .width = 99999}};
  const NetworkLayout layout(given);
  ASSERT_EQ(layout.columns().size(), 3U);
  EXPECT_EQ(layout.columns().at(0).column, NetworkColumn::kProcess);
  EXPECT_EQ(layout.columns().at(1).width, kNarrowestColumn);
  EXPECT_EQ(layout.columns().at(2).width, kWidestColumn);
}

}  // namespace
}  // namespace qi::snapshot
