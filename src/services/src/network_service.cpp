#include "qi/services/network_service.h"

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <stop_token>
#include <utility>
#include <vector>

#include "coalesced_watch.h"
#include "delivering_task.h"
#include "delivery.h"
#include "endpoint_table_report.h"
#include "network_arrange.h"
#include "network_counting.h"
#include "network_service_detail.h"
#include "qi/common/log_sink.h"
#include "qi/enrich/address_names.h"
#include "qi/native/probes.h"
#include "qi/snapshot/endpoint_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using detail::DeliveringTask;
using detail::TicketOf;
using Snapshot = std::shared_ptr<const snapshot::EndpointSnapshot>;

class SystemNetworkService final : public NetworkService {
 public:
  SystemNetworkService(const NetworkContext& context,
                       std::shared_ptr<snapshot::EndpointSnapshotter> snapshotter)
      : workers_(context.workers),
        dispatcher_(context.dispatcher),
        snapshotter_(std::move(snapshotter)),
        names_(std::make_shared<enrich::AddressNames>(
            *context.workers, std::make_shared<enrich::SystemNameLookup>())),
        report_(std::make_shared<detail::TableReport>(*context.log)),
        watch_(*context.dispatcher, L"network watch"),
        counting_(*context.workers, *context.dispatcher, *context.log,
                  detail::MakeSystemCounterSource(*context.workers)) {}
  SystemNetworkService(const SystemNetworkService&) = delete;
  SystemNetworkService& operator=(const SystemNetworkService&) = delete;
  SystemNetworkService(SystemNetworkService&&) = delete;
  SystemNetworkService& operator=(SystemNetworkService&&) = delete;
  ~SystemNetworkService() override { StopWatching(); }

  // Each Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket Take(std::uint64_t generation, BusyGuard busy, Completion<Snapshot> done) override {
    return TicketOf(workers_->Submit(
        workers::Pool::kIo, L"endpoint snapshot",
        DeliveringTask(MakeDelivery(L"endpoint snapshot result", generation, std::move(busy),
                                    Busy::kBusy, std::move(done)),
                       [snapshotter = snapshotter_, report = report_](const std::stop_token& stop) {
                         Result<Snapshot> taken = snapshotter->Take(stop);
                         if (taken) {
                           report->NoteTaken(**taken);
                         }
                         return taken;
                       })));
  }

  void Watch(std::chrono::milliseconds interval, std::uint64_t generation,
             Updates<Snapshot> updates) override {
    timer_.Cancel();
    // The rows a TIME_WAIT row takes its owner from are those of this watch only.
    snapshotter_->ForgetConnections();
    watch_.Watch(generation, std::move(updates));
    // A snapshot of this watch offers nothing once a StopWatching follows: a later Watch never
    // receives one read before the stop.
    const std::uint64_t epoch = watch_.Epoch();
    static_cast<void>(workers_->Submit(
        workers::Pool::kIo, L"endpoint watch start",
        [snapshotter = snapshotter_, report = report_, watch = watch_, epoch](
            const std::stop_token& stop) { Offer(*snapshotter, *report, watch, epoch, stop); }));
    timer_ = workers_->Every(
        interval, workers::Pool::kIo, L"endpoint watch",
        [snapshotter = snapshotter_, report = report_, watch = watch_,
         epoch](const std::stop_token& stop) { Offer(*snapshotter, *report, watch, epoch, stop); });
  }

  void StopWatching() override {
    timer_.Cancel();
    timer_ = workers::TimerHandle();
    watch_.Stop();
    snapshotter_->ForgetConnections();
  }

  // Two sites: a site states one busy kind.
  Ticket Arrange(NetworkArrangeRequest request, std::uint64_t generation, BusyGuard busy,
                 Completion<std::shared_ptr<const NetworkRows>> done) override {
    auto work = [input = std::move(request)](const std::stop_token& /*stop*/) {
      return Result<std::shared_ptr<const NetworkRows>>(
          std::make_shared<const NetworkRows>(detail::ArrangeEndpoints(input)));
    };
    if (busy.raises_busy()) {
      return TicketOf(workers_->Submit(
          workers::Pool::kCpu, L"arrange endpoints",
          DeliveringTask(MakeDelivery(L"arrange endpoints result", generation, std::move(busy),
                                      Busy::kBusy, std::move(done)),
                         std::move(work))));
    }
    return TicketOf(workers_->Submit(
        workers::Pool::kCpu, L"arrange endpoint snapshot",
        DeliveringTask(MakeDelivery(L"arrange endpoint snapshot result", generation,
                                    std::move(busy), Busy::kContinuous, std::move(done)),
                       std::move(work))));
  }

  void Count(std::chrono::milliseconds interval, std::uint64_t generation,
             Updates<CounterUpdate> updates) override {
    counting_.Count(interval, generation, std::move(updates));
  }

  void StopCounting() override { counting_.Stop(); }

  Ticket Resolve(std::vector<snapshot::IpAddress> addresses, std::uint64_t generation,
                 Completion<std::shared_ptr<const AddressNameMap>> done) override {
    return TicketOf(workers_->Submit(
        workers::Pool::kIo, L"address names",
        DeliveringTask(MakeDelivery(L"address names result", generation, BusyGuard(),
                                    Busy::kContinuous, std::move(done)),
                       [names = names_, input = std::move(addresses)](const std::stop_token& stop) {
                         const enrich::AddressAnswers answers = names->Resolve(input, stop);
                         if (stop.stop_requested()) {
                           return Result<std::shared_ptr<const AddressNameMap>>(std::unexpected(
                               Error::Win32(kErrorCancelled, L"address names canceled")));
                         }
                         return Result<std::shared_ptr<const AddressNameMap>>(
                             std::make_shared<const AddressNameMap>(answers.begin(),
                                                                    answers.end()));
                       }),
        workers::Priority::kLazy));
  }

 private:
  // One snapshot for the watch of `epoch`; a canceled one offers nothing.
  static void Offer(snapshot::EndpointSnapshotter& snapshotter, detail::TableReport& report,
                    const detail::CoalescedWatch<Snapshot>& watch, std::uint64_t epoch,
                    const std::stop_token& stop) {
    Result<Snapshot> taken = snapshotter.Take(stop);
    if (taken) {
      report.NoteWatched(**taken);
      watch.OfferFrom(epoch, *std::move(taken));
    }
  }

  template <typename T>
  [[nodiscard]] std::unique_ptr<detail::Delivery<T>> MakeDelivery(workers::TaskName name,
                                                                  std::uint64_t generation,
                                                                  BusyGuard busy, Busy stated,
                                                                  Completion<T> done) {
    return std::make_unique<detail::Delivery<T>>(*dispatcher_, name, generation, std::move(busy),
                                                 stated, std::move(done));
  }

  workers::Workers* workers_;
  workers::Dispatcher* dispatcher_;
  std::shared_ptr<snapshot::EndpointSnapshotter> snapshotter_;
  std::shared_ptr<enrich::AddressNames> names_;
  std::shared_ptr<detail::TableReport> report_;
  detail::CoalescedWatch<Snapshot> watch_;
  workers::TimerHandle timer_;
  detail::NetworkCounting counting_;
};

}  // namespace

namespace detail {

std::unique_ptr<NetworkService> MakeNetworkService(
    const NetworkContext& context, std::shared_ptr<snapshot::EndpointSnapshotter> snapshotter) {
  return std::make_unique<SystemNetworkService>(context, std::move(snapshotter));
}

}  // namespace detail

std::unique_ptr<NetworkService> MakeNetworkService(const NetworkContext& context) {
  return detail::MakeNetworkService(context,
                                    std::make_shared<snapshot::EndpointSnapshotter>(
                                        std::make_unique<snapshot::SystemEndpointSource>(),
                                        snapshot::ChooseProcessList(*context.report, *context.log),
                                        std::make_unique<snapshot::NativeProcessOpener>()));
}

}  // namespace qi::services
