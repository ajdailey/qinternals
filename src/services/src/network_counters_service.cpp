#include "qi/services/network_counters_service.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>

#include "network_counting.h"
#include "qi/services/network_counters.h"
#include "qi/services/operation.h"

namespace qi::services {
namespace {

class CountersService final : public NetworkCountersService {
 public:
  CountersService(const NetworkCountersContext& context,
                  std::unique_ptr<detail::CounterSource> source)
      : counting_(*context.workers, *context.dispatcher, *context.log, std::move(source)) {}

  void Count(CounterSubscriber subscriber, std::chrono::milliseconds interval,
             std::uint64_t generation, Updates<CounterUpdate> updates) override {
    counting_.Count(subscriber, interval, generation, std::move(updates));
  }
  void Stop(CounterSubscriber subscriber) override { counting_.Stop(subscriber); }

 private:
  detail::NetworkCounting counting_;
};

}  // namespace

namespace detail {

std::unique_ptr<NetworkCountersService> MakeNetworkCountersService(
    const NetworkCountersContext& context, std::unique_ptr<CounterSource> source) {
  return std::make_unique<CountersService>(context, std::move(source));
}

}  // namespace detail

std::unique_ptr<NetworkCountersService> MakeNetworkCountersService(
    const NetworkCountersContext& context) {
  return detail::MakeNetworkCountersService(context,
                                            detail::MakeSystemCounterSource(*context.workers));
}

}  // namespace qi::services
