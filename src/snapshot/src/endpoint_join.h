#pragma once

#include <span>
#include <vector>

#include "qi/native/endpoints.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot::detail {

// The row of a table entry, without owner or service. A TCP state outside MIB_TCP_STATE is kNone.
[[nodiscard]] EndpointRow RowOf(const native::EndpointEntry& entry);

// Sets each row's owner from `processes` (any order): of the processes with the row's PID, the
// newest created at or before the socket (any, when either time is 0). A row whose PID no such
// process has gets owner_exited; PID 0 gets no owner.
void JoinOwners(std::span<EndpointRow> rows, std::span<const ProcessRow> processes);

}  // namespace qi::snapshot::detail
