#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "qi/services/operation.h"
#include "qi/snapshot/dotnet.h"

namespace qi::snapshot {
class DotNetDetector;
}  // namespace qi::snapshot

namespace qi::workers {
class Dispatcher;
class Workers;
}  // namespace qi::workers

namespace qi::services {

// The .NET check of processes, for the controllers. Called on the controller thread; every result
// arrives there through the Dispatcher.
class DotNetService {
 public:
  DotNetService() = default;
  DotNetService(const DotNetService&) = delete;
  DotNetService& operator=(const DotNetService&) = delete;
  DotNetService(DotNetService&&) = delete;
  DotNetService& operator=(DotNetService&&) = delete;
  virtual ~DotNetService() = default;

  // Continuous, lazy tier: snapshot::DotNetDetector::Detect for each of `processes`, one after the
  // other on one I/O worker in background mode. Fails with ERROR_CANCELLED after Cancel, which
  // takes effect between two processes.
  [[nodiscard]] virtual Ticket Detect(
      std::vector<snapshot::DotNetQuery> processes, std::uint64_t generation,
      Completion<std::shared_ptr<const snapshot::DotNetResults>> done) = 0;
};

// The DotNetService over `detector`, running its tasks on `workers` and delivering through
// `dispatcher`; both outlive the service.
[[nodiscard]] std::unique_ptr<DotNetService> MakeDotNetService(
    std::unique_ptr<snapshot::DotNetDetector> detector, workers::Workers& workers,
    workers::Dispatcher& dispatcher);

}  // namespace qi::services
