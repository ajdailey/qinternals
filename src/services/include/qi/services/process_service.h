#pragma once

#include <chrono>
#include <cstdint>
#include <memory>

#include "qi/common/process_key.h"
#include "qi/history/published.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::workers {
class Dispatcher;
class Workers;
}  // namespace qi::workers

namespace qi::history {
class AmbientRefresh;
}  // namespace qi::history

namespace qi::services {

// The process and system snapshots and the counter history, for the controllers. Called on the
// controller thread; every result arrives there through the Dispatcher.
class ProcessService {
 public:
  ProcessService() = default;
  ProcessService(const ProcessService&) = delete;
  ProcessService& operator=(const ProcessService&) = delete;
  ProcessService(ProcessService&&) = delete;
  ProcessService& operator=(ProcessService&&) = delete;
  virtual ~ProcessService() = default;

  // Continuous: delivers each snapshot pair the ambient refresh publishes, coalesced (a pair not
  // yet delivered is replaced by a newer one), until StopWatching or a later Watch, which
  // replaces `updates`.
  virtual void Watch(std::uint64_t generation, Updates<history::Latest> updates) = 0;
  virtual void StopWatching() = 0;
  // Restarts the ambient refresh's timer at `interval`.
  virtual void SetInterval(std::chrono::milliseconds interval) = 0;
  // The per-process columns the ambient runs read, from the next one on.
  virtual void SetColumns(snapshot::ColumnSet columns) = 0;
  // Busy: one ambient run now on the I/O pool, after a run in progress; the pair it publishes
  // also reaches Watch. `busy` must raise the busy count (Busy::kBusy); otherwise
  // std::logic_error and nothing runs. It is released on the controller thread before `done` runs.
  [[nodiscard]] virtual Ticket RefreshNow(std::uint64_t generation, BusyGuard busy,
                                          Completion<history::Latest> done) = 0;
  // Orders and filters `request`'s snapshot on the CPU pool (snapshot::Arrange). Busy when `busy`
  // raises the busy count (the user's filter, sort, row, highlight or heatmap choice), continuous
  // when it does not or is empty (a new snapshot pair). The guard is released on the controller
  // thread before `done` runs.
  [[nodiscard]] virtual Ticket Arrange(
      snapshot::ArrangeRequest request, std::uint64_t generation, BusyGuard busy,
      Completion<std::shared_ptr<const snapshot::ArrangedRows>> done) = 0;
  // Continuous: a copy of the system counter history, on the CPU pool.
  [[nodiscard]] virtual Ticket ReadSystemHistory(
      std::uint64_t generation, Completion<std::shared_ptr<const history::SystemSlice>> done) = 0;
  // Continuous: a copy of the counter history of `key`, on the CPU pool; null when the process
  // has no ring.
  [[nodiscard]] virtual Ticket ReadProcessHistory(
      const ProcessKey& key, std::uint64_t generation,
      Completion<std::shared_ptr<const history::ProcessSlice>> done) = 0;
};

// The ProcessService over `ambient`, running its tasks on `workers` and delivering through
// `dispatcher`. `ambient`, `workers` and `dispatcher` outlive the service, and the service and
// `ambient` stay until Workers' shutdown has joined its threads: a queued task uses both.
[[nodiscard]] std::unique_ptr<ProcessService> MakeAmbientProcessService(
    history::AmbientRefresh& ambient, workers::Workers& workers, workers::Dispatcher& dispatcher);

}  // namespace qi::services
