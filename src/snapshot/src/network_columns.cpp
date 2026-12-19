#include "qi/snapshot/network_columns.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <vector>

#include "qi/snapshot/column_choice.h"

namespace qi::snapshot {
namespace {

// Every column at its default width at 96 DPI, in NetworkColumn order.
constexpr std::array<ShownNetworkColumn, kNetworkColumnCount> kOffered{{
    {.column = NetworkColumn::kProcess, .width = 160},
    {.column = NetworkColumn::kPid, .width = 60},
    {.column = NetworkColumn::kService, .width = 110},
    {.column = NetworkColumn::kProtocol, .width = 60},
    {.column = NetworkColumn::kLocal, .width = 190},
    {.column = NetworkColumn::kRemote, .width = 220},
    {.column = NetworkColumn::kState, .width = 100},
    {.column = NetworkColumn::kSent, .width = 80},
    {.column = NetworkColumn::kReceived, .width = 80},
    {.column = NetworkColumn::kCreated, .width = 150},
    {.column = NetworkColumn::kSendRate, .width = 90},
    {.column = NetworkColumn::kReceiveRate, .width = 90},
    {.column = NetworkColumn::kPacketsSent, .width = 90},
    {.column = NetworkColumn::kPacketsReceived, .width = 100},
}};

[[nodiscard]] consteval bool OfferedFollowTheColumns() {
  for (std::size_t i = 0; i < kOffered.size(); ++i) {
    if (static_cast<std::size_t>(kOffered.at(i).column) != i) {
      return false;
    }
  }
  return true;
}
static_assert(OfferedFollowTheColumns(), "one width per NetworkColumn, in order");

}  // namespace

NetworkLayout::NetworkLayout() {
  const std::span<const ShownNetworkColumn> defaults =
      std::span(kOffered).first(kDefaultNetworkColumnCount);
  columns_.assign(defaults.begin(), defaults.end());
}

NetworkLayout::NetworkLayout(std::span<const ShownNetworkColumn> columns)
    : columns_(HeldColumns(columns, NetworkColumn::kProcess, kOffered.front().width)) {}

bool NetworkLayout::Shows(NetworkColumn column) const {
  return std::ranges::contains(columns_, column, &ShownNetworkColumn::column);
}

NetworkLayout NetworkLayout::WithShown(std::span<const NetworkColumn> chosen) const {
  return NetworkLayout(
      ChosenColumns<NetworkColumn>(columns_, chosen, NetworkColumn::kProcess, kOffered));
}

}  // namespace qi::snapshot
