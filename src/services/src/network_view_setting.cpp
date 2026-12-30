#include "network_view_setting.h"

#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "column_setting.h"
#include "qi/services/network_choices.h"
#include "qi/settings/settings.h"
#include "qi/snapshot/network_columns.h"

namespace qi::services::detail {
namespace {

using settings::Settings;
using snapshot::NetworkColumn;
using snapshot::NetworkLayout;

// The names qinternals.conf holds: a changed one loses the choices saved under it.
constexpr std::array<Named<NetworkColumn>, snapshot::kNetworkColumnCount> kColumnNames{{
    {L"process", NetworkColumn::kProcess},
    {L"pid", NetworkColumn::kPid},
    {L"service", NetworkColumn::kService},
    {L"protocol", NetworkColumn::kProtocol},
    {L"local", NetworkColumn::kLocal},
    {L"remote", NetworkColumn::kRemote},
    {L"state", NetworkColumn::kState},
    {L"sent", NetworkColumn::kSent},
    {L"received", NetworkColumn::kReceived},
    {L"created", NetworkColumn::kCreated},
    {L"send_rate", NetworkColumn::kSendRate},
    {L"receive_rate", NetworkColumn::kReceiveRate},
    {L"packets_sent", NetworkColumn::kPacketsSent},
    {L"packets_received", NetworkColumn::kPacketsReceived},
}};
static_assert(LongestColumnsText(kColumnNames) <= settings::kLongestViewValue);
constexpr std::wstring_view kAscending = L"asc";
constexpr std::wstring_view kDescending = L"desc";
constexpr std::wstring_view kTrue = L"true";
constexpr std::wstring_view kFalse = L"false";

// <column>.asc or <column>.desc; nullopt for anything else.
[[nodiscard]] std::optional<NetworkOrder> OrderOf(std::wstring_view text) {
  const auto [name, direction] = Cut(text, L'.');
  const std::optional<NetworkColumn> column = ValueNamed(kColumnNames, name);
  if (!column || (direction != kAscending && direction != kDescending)) {
    return std::nullopt;
  }
  return NetworkOrder{.column = *column, .descending = direction == kDescending};
}

}  // namespace

NetworkViewChoice NetworkViewOf(const Settings& settings) {
  const auto text = [&settings](std::wstring_view key) {
    return settings.Value(key).value_or(std::wstring());
  };
  NetworkViewChoice choice;
  choice.resolve = text(settings::kNetworkResolveKey) != kFalse;
  const std::vector<snapshot::ShownNetworkColumn> columns =
      ColumnsOfText(text(settings::kNetworkColumnsKey), kColumnNames);
  if (!columns.empty()) {
    choice.columns = NetworkLayout(columns);
  }
  choice.order = OrderOf(text(settings::kNetworkOrderKey));
  return choice;
}

Settings WithResolve(const Settings& settings, bool resolve) {
  return settings.WithValue(settings::kNetworkResolveKey, resolve ? kTrue : kFalse);
}

Settings WithNetworkColumns(const Settings& settings, const NetworkLayout& columns,
                            const std::optional<NetworkOrder>& order) {
  // The default layout and key order have no key: a later build's defaults reach them.
  const Settings laid_out =
      columns == NetworkLayout()
          ? settings.WithoutValue(settings::kNetworkColumnsKey)
          : settings.WithValue(settings::kNetworkColumnsKey,
                               ColumnsText<NetworkColumn>(columns.columns(), kColumnNames));
  return order ? laid_out.WithValue(settings::kNetworkOrderKey,
                                    std::format(L"{}.{}", NameOf(kColumnNames, order->column),
                                                order->descending ? kDescending : kAscending))
               : laid_out.WithoutValue(settings::kNetworkOrderKey);
}

}  // namespace qi::services::detail
