#include "qi/services/network_counters_service.h"

#include <memory>

#include "counter_source.h"
#include "counting.h"

namespace qi::services {

std::unique_ptr<NetworkCountersService> MakeNetworkCountersService(const CountersContext& context) {
  return std::make_unique<detail::NetworkCounting>(
      *context.workers, *context.dispatcher, *context.log,
      detail::MakeNetworkCounterSource(*context.workers));
}

}  // namespace qi::services
