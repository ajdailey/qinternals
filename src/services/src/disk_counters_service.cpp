#include "qi/services/disk_counters_service.h"

#include <memory>

#include "counter_source.h"
#include "counting.h"

namespace qi::services {

std::unique_ptr<DiskCountersService> MakeDiskCountersService(const CountersContext& context) {
  return std::make_unique<detail::DiskCounting>(*context.workers, *context.dispatcher, *context.log,
                                                detail::MakeDiskCounterSource(*context.workers));
}

}  // namespace qi::services
