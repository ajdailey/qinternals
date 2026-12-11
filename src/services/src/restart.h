#pragma once

#include <memory>

#include "qi/services/restart_service.h"
#include "qi/services/shell_services.h"

namespace qi::services::detail {

// The RestartService over `context`: its launcher, its arguments, its log.
[[nodiscard]] std::unique_ptr<RestartService> MakeRestartService(const ShellContext& context);

}  // namespace qi::services::detail
