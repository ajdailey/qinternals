// ProcessesController's part of the counters sessions: when the Processes tab counts, for the
// Network and Disk columns, and the counts an arrangement reads.

#include <memory>

#include "qi/controllers/processes_controller.h"
#include "qi/services/busy.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/process_activity.h"

namespace qi::controllers {
namespace {

template <typename Counts>
[[nodiscard]] bool HasRates(const std::shared_ptr<const snapshot::ProcessActivity<Counts>>& shown) {
  return shown && shown->rates_known;
}

}  // namespace

void ProcessesController::FollowCounters() {
  const bool shows = started_ && !stopped() && visible_ && !minimized_;
  const auto follow = [this, shows](auto& counters, snapshot::ProcessColumn column) {
    if (shows && choice_.columns.Shows(column)) {
      counters.Show(choice_.interval);
    } else {
      counters.Hide();
    }
  };
  follow(traffic_, snapshot::ProcessColumn::kNetwork);
  follow(disk_, snapshot::ProcessColumn::kDisk);
  // Hidden, neither has rates unless paused: the next show's first table with rates arranges.
  traffic_rated_ = traffic_rated_ && HasRates(TrafficShown());
  disk_rated_ = disk_rated_ && HasRates(disk_.table());
}

std::shared_ptr<const snapshot::ProcessTraffic> ProcessesController::TrafficShown() const {
  const std::shared_ptr<const services::NetworkCounterTable>& table = traffic_.table();
  return table ? table->traffic : nullptr;
}

void ProcessesController::OnCounters() {
  const bool traffic = HasRates(TrafficShown());
  const bool disk = HasRates(disk_.table());
  if ((traffic && !traffic_rated_) || (disk && !disk_rated_)) {
    RequestArrangement(services::Busy::kContinuous);
  }
  traffic_rated_ = traffic;
  disk_rated_ = disk;
  Publish();
}

}  // namespace qi::controllers
