#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/controllers/controller_base.h"
#include "qi/services/dotnet_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/dotnet.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::controllers {

// How long after the check before each recheck comes: a process can load a runtime after it
// started. After the last one a process without .NET keeps its result until it exits.
inline constexpr std::array<std::chrono::seconds, 3> kDotNetRechecks{
    std::chrono::seconds{5}, std::chrono::seconds{30}, std::chrono::seconds{120}};
// The processes one DotNetService::Detect checks.
inline constexpr std::size_t kDotNetBatch = 16;

// Which processes run .NET, for the Processes tab's highlight: a lazy-tier cache by ProcessKey,
// filled through DotNetService for the rows on screen, one batch at a time, the top row first. A
// process is checked when first on screen. One with evidence of .NET is not checked again; one
// without, or whose evidence could not be read, is checked again when on screen after each of
// kDotNetRechecks. The clock is the snapshots' own (ProcessSnapshot::taken). A process scrolled
// away before its batch starts is not checked, and one that left the snapshot is forgotten.
// Confined to the controller thread; the service outlives it.
class DotNetTracker final : public ControllerBase {
 public:
  // `changed` runs after a batch that changed what the rows show: a process found to run .NET, or a
  // reason appearing or going.
  DotNetTracker(services::DotNetService& service, std::function<void()> changed);
  DotNetTracker(const DotNetTracker&) = delete;
  DotNetTracker& operator=(const DotNetTracker&) = delete;
  DotNetTracker(DotNetTracker&&) = delete;
  DotNetTracker& operator=(DotNetTracker&&) = delete;
  ~DotNetTracker();

  // The rows of `processes` on screen, top first; null does nothing.
  void Show(std::shared_ptr<const snapshot::ProcessSnapshot> processes,
            std::vector<ProcessKey> on_screen);
  // Whether a check can start, true at first: not while the highlight is off or the rows are
  // hidden. A batch in flight completes; turned on again, the rows last shown are checked.
  void SetActive(bool active);
  // Shutdown step 1: the check canceled, and no result applied from here on. Idempotent.
  void Stop();

  // Immutable, replaced when a result changes.
  [[nodiscard]] const std::shared_ptr<const snapshot::DotNetResults>& results() const noexcept {
    return results_;
  }

 private:
  struct Check {
    std::size_t done = 0;                        // Checks made.
    std::chrono::steady_clock::time_point last;  // The snapshot of the last one.
  };

  // Starts a batch of the processes on screen that are due, unless one runs.
  void Update();
  // Whether `process` is due in the snapshot shown.
  [[nodiscard]] bool Due(const ProcessKey& process) const;
  void OnDone(std::uint64_t generation,
              const Result<std::shared_ptr<const snapshot::DotNetResults>>& result);
  // Forgets the processes the snapshot lacks.
  void Forget();

  services::DotNetService& service_;
  std::function<void()> changed_;
  std::shared_ptr<const snapshot::ProcessSnapshot> processes_;
  std::vector<ProcessKey> on_screen_;
  std::map<ProcessKey, Check> checks_;
  std::shared_ptr<const snapshot::DotNetResults> results_ =
      std::make_shared<const snapshot::DotNetResults>();
  std::chrono::steady_clock::time_point batch_taken_;  // The snapshot of the batch in flight.
  bool checking_ = false;
  bool active_ = true;
  services::Ticket ticket_;
};

}  // namespace qi::controllers
