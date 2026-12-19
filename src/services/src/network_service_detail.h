#pragma once

#include <memory>

#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshotter.h"

namespace qi::services::detail {

// MakeNetworkService with the endpoint snapshots of `snapshotter`.
[[nodiscard]] std::unique_ptr<NetworkService> MakeNetworkService(
    const NetworkContext& context, std::shared_ptr<snapshot::EndpointSnapshotter> snapshotter);

}  // namespace qi::services::detail
