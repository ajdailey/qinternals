#pragma once

#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshot.h"

namespace qi::services::detail {

// Whether `row` passes `filter`.
[[nodiscard]] bool Passes(const NetworkFilter& filter, const snapshot::EndpointRow& row);

// The rows `request` makes: its snapshot's rows that pass the filter, marked new or changed by
// snapshot::Diff against `previous`, and the closed rows of `previous` that pass it, in key order.
[[nodiscard]] NetworkRows ArrangeEndpoints(const NetworkArrangeRequest& request);

}  // namespace qi::services::detail
