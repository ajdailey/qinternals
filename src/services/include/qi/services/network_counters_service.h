#pragma once

#include <memory>

#include "qi/services/counters_service.h"
#include "qi/services/network_counters.h"

namespace qi::services {

// The network counters session: Microsoft-Windows-Kernel-Network in a private real-time session.
using NetworkCountersService = CountersService<NetworkCounterTable>;

// The NetworkCountersService over this system's Kernel-Network session.
[[nodiscard]] std::unique_ptr<NetworkCountersService> MakeNetworkCountersService(
    const CountersContext& context);

}  // namespace qi::services
