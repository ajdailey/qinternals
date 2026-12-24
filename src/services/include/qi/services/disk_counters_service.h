#pragma once

#include <memory>

#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/snapshot/process_activity.h"

namespace qi::services {

// One delivery of DiskCountersService::Count.
using DiskCounterUpdate = CounterUpdateOf<snapshot::ProcessDisk>;

// The disk counters session: Microsoft-Windows-Kernel-Disk in a private real-time session.
using DiskCountersService = CountersService<snapshot::ProcessDisk>;

// The DiskCountersService over this system's Kernel-Disk session.
[[nodiscard]] std::unique_ptr<DiskCountersService> MakeDiskCountersService(
    const CountersContext& context);

}  // namespace qi::services
