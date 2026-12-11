#pragma once

#include "qi/services/settings_service.h"
#include "qi/settings/settings.h"

namespace qi::services::detail {

// The Processes tab's choices as `settings` holds them, and `settings` with `choice`.
[[nodiscard]] ProcessesViewChoice ProcessesViewOf(const settings::Settings& settings);
[[nodiscard]] settings::Settings WithProcessesView(const settings::Settings& settings,
                                                   const ProcessesViewChoice& choice);

}  // namespace qi::services::detail
