#include "qi/services/dotnet_service.h"

#include <cstdint>
#include <expected>
#include <memory>
#include <stop_token>
#include <utility>
#include <vector>

#include "delivering_task.h"
#include "delivery.h"
#include "qi/common/error.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/snapshot/dotnet_detector.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using detail::DeliveringTask;
using detail::TicketOf;

using Results = std::shared_ptr<const snapshot::DotNetResults>;

class WorkerDotNetService final : public DotNetService {
 public:
  WorkerDotNetService(std::unique_ptr<snapshot::DotNetDetector> detector, workers::Workers& workers,
                      workers::Dispatcher& dispatcher)
      : detector_(std::move(detector)), workers_(&workers), dispatcher_(&dispatcher) {}

  // The Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket Detect(std::vector<snapshot::DotNetQuery> processes, std::uint64_t generation,
                Completion<Results> done) override {
    return TicketOf(workers_->Submit(
        workers::Pool::kIo, L"dotnet check",
        DeliveringTask(
            MakeDelivery(L"dotnet check result", generation, Busy::kContinuous, std::move(done)),
            [detector = detector_, queries = std::move(processes)](const std::stop_token& stop) {
              return Check(*detector, queries, stop);
            }),
        workers::Priority::kLazy));
  }

 private:
  // One check, run on an I/O worker.
  [[nodiscard]] static Result<Results> Check(snapshot::DotNetDetector& detector,
                                             const std::vector<snapshot::DotNetQuery>& queries,
                                             const std::stop_token& stop) {
    auto results = std::make_shared<snapshot::DotNetResults>();
    for (const snapshot::DotNetQuery& query : queries) {
      if (stop.stop_requested()) {
        return std::unexpected(Error::Win32(kErrorCancelled, L".NET check canceled"));
      }
      results->insert_or_assign(query.process, detector.Detect(query, stop));
    }
    if (stop.stop_requested()) {  // It can have cut the last check short.
      return std::unexpected(Error::Win32(kErrorCancelled, L".NET check canceled"));
    }
    return Results(std::move(results));
  }

  [[nodiscard]] std::unique_ptr<detail::Delivery<Results>> MakeDelivery(workers::TaskName name,
                                                                        std::uint64_t generation,
                                                                        Busy stated,
                                                                        Completion<Results> done) {
    return std::make_unique<detail::Delivery<Results>>(*dispatcher_, name, generation, BusyGuard(),
                                                       stated, std::move(done));
  }

  // Shared with the queued tasks.
  std::shared_ptr<snapshot::DotNetDetector> detector_;
  workers::Workers* workers_;
  workers::Dispatcher* dispatcher_;
};

}  // namespace

std::unique_ptr<DotNetService> MakeDotNetService(std::unique_ptr<snapshot::DotNetDetector> detector,
                                                 workers::Workers& workers,
                                                 workers::Dispatcher& dispatcher) {
  return std::make_unique<WorkerDotNetService>(std::move(detector), workers, dispatcher);
}

}  // namespace qi::services
