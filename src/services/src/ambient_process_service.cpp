#include <chrono>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <utility>

#include "coalesced_watch.h"
#include "delivering_task.h"
#include "delivery.h"
#include "qi/common/process_key.h"
#include "qi/history/ambient_refresh.h"
#include "qi/history/published.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/services/process_service.h"
#include "qi/snapshot/arrange.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/operation.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using detail::DeliveringTask;
using detail::TicketOf;

class AmbientProcessService final : public ProcessService {
 public:
  AmbientProcessService(history::AmbientRefresh& ambient, workers::Workers& workers,
                        workers::Dispatcher& dispatcher)
      : ambient_(&ambient),
        workers_(&workers),
        dispatcher_(&dispatcher),
        watch_(dispatcher, L"process watch") {
    ambient_->SetPublished(
        [watch = watch_](const history::Latest& latest) { watch.Offer(latest); });
  }
  AmbientProcessService(const AmbientProcessService&) = delete;
  AmbientProcessService& operator=(const AmbientProcessService&) = delete;
  AmbientProcessService(AmbientProcessService&&) = delete;
  AmbientProcessService& operator=(AmbientProcessService&&) = delete;
  ~AmbientProcessService() override { ambient_->SetPublished(history::Listener()); }

  void Watch(std::uint64_t generation, Updates<history::Latest> updates) override {
    watch_.Watch(generation, std::move(updates));
  }

  void StopWatching() override { watch_.Stop(); }

  void SetInterval(std::chrono::milliseconds interval) override { ambient_->Start(interval); }

  void SetColumns(snapshot::ColumnSet columns) override { ambient_->SetColumns(columns); }

  // Each Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket RefreshNow(std::uint64_t generation, BusyGuard busy,
                    Completion<history::Latest> done) override {
    return TicketOf(workers_->Submit(
        workers::Pool::kIo, L"refresh now",
        DeliveringTask(
            MakeDelivery(L"refresh now result", generation, std::move(busy), Busy::kBusy,
                         std::move(done)),
            [ambient = ambient_](const std::stop_token& stop) { return ambient->RunNow(stop); })));
  }

  // Two sites: a site states one busy kind.
  Ticket Arrange(snapshot::ArrangeRequest request, std::uint64_t generation, BusyGuard busy,
                 Completion<std::shared_ptr<const snapshot::ArrangedRows>> done) override {
    auto work = [input = std::move(request)](const std::stop_token& /*stop*/) {
      return Result<std::shared_ptr<const snapshot::ArrangedRows>>(
          std::make_shared<const snapshot::ArrangedRows>(snapshot::Arrange(input)));
    };
    if (busy.raises_busy()) {
      return TicketOf(workers_->Submit(
          workers::Pool::kCpu, L"arrange rows",
          DeliveringTask(MakeDelivery(L"arrange rows result", generation, std::move(busy),
                                      Busy::kBusy, std::move(done)),
                         std::move(work))));
    }
    return TicketOf(workers_->Submit(
        workers::Pool::kCpu, L"arrange new pair",
        DeliveringTask(MakeDelivery(L"arrange new pair result", generation, std::move(busy),
                                    Busy::kContinuous, std::move(done)),
                       std::move(work))));
  }

  Ticket ReadSystemHistory(std::uint64_t generation,
                           Completion<std::shared_ptr<const history::SystemSlice>> done) override {
    return TicketOf(workers_->Submit(
        workers::Pool::kCpu, L"system history",
        DeliveringTask(MakeDelivery(L"system history result", generation, BusyGuard(),
                                    Busy::kContinuous, std::move(done)),
                       [ambient = ambient_](const std::stop_token& /*stop*/) {
                         return Result<std::shared_ptr<const history::SystemSlice>>(
                             ambient->history().System());
                       })));
  }

  Ticket ReadProcessHistory(
      const ProcessKey& key, std::uint64_t generation,
      Completion<std::shared_ptr<const history::ProcessSlice>> done) override {
    return TicketOf(workers_->Submit(
        workers::Pool::kCpu, L"process history",
        DeliveringTask(MakeDelivery(L"process history result", generation, BusyGuard(),
                                    Busy::kContinuous, std::move(done)),
                       [ambient = ambient_, key](const std::stop_token& /*stop*/) {
                         return Result<std::shared_ptr<const history::ProcessSlice>>(
                             ambient->history().Process(key));
                       })));
  }

 private:
  template <typename T>
  [[nodiscard]] std::unique_ptr<detail::Delivery<T>> MakeDelivery(workers::TaskName name,
                                                                  std::uint64_t generation,
                                                                  BusyGuard busy, Busy stated,
                                                                  Completion<T> done) {
    return std::make_unique<detail::Delivery<T>>(*dispatcher_, name, generation, std::move(busy),
                                                 stated, std::move(done));
  }

  history::AmbientRefresh* ambient_;
  workers::Workers* workers_;
  workers::Dispatcher* dispatcher_;
  detail::CoalescedWatch<history::Latest> watch_;
};

}  // namespace

std::unique_ptr<ProcessService> MakeAmbientProcessService(history::AmbientRefresh& ambient,
                                                          workers::Workers& workers,
                                                          workers::Dispatcher& dispatcher) {
  return std::make_unique<AmbientProcessService>(ambient, workers, dispatcher);
}

}  // namespace qi::services
