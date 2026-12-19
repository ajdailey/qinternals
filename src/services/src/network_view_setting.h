#pragma once

#include <optional>

#include "qi/services/network_choices.h"
#include "qi/settings/settings.h"
#include "qi/snapshot/network_columns.h"

namespace qi::services::detail {

// The Network tab's choices as `settings` holds them, and `settings` with each. A value this
// version cannot read takes its default.
[[nodiscard]] NetworkViewChoice NetworkViewOf(const settings::Settings& settings);
[[nodiscard]] settings::Settings WithResolve(const settings::Settings& settings, bool resolve);
[[nodiscard]] settings::Settings WithNetworkColumns(const settings::Settings& settings,
                                                    const snapshot::NetworkLayout& columns,
                                                    const std::optional<NetworkOrder>& order);

}  // namespace qi::services::detail
