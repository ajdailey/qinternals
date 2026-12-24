// ProcessesController's part of the counters sessions: when the Processes tab counts, for the
// Network and Disk columns, and the counts an arrangement reads.

#include <memory>

#include "qi/controllers/processes_controller.h"
#include "qi/services/busy.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/process_activity.h"

namespace qi::controllers {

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
  // Hidden, neither has counts unless paused: the first table of the next show arranges.
  traffic_shown_ = traffic_shown_ && TrafficShown() != nullptr;
  disk_shown_ = disk_shown_ && disk_.table() != nullptr;
}

std::shared_ptr<const snapshot::ProcessTraffic> ProcessesController::TrafficShown() const {
  const std::shared_ptr<const services::NetworkCounterTable>& table = traffic_.table();
  return table ? table->traffic : nullptr;
}

void ProcessesController::OnCounters() {
  const bool traffic = TrafficShown() != nullptr;
  const bool disk = disk_.table() != nullptr;
  if ((traffic && !traffic_shown_) || (disk && !disk_shown_)) {
    RequestArrangement(services::Busy::kContinuous);
  }
  traffic_shown_ = traffic;
  disk_shown_ = disk;
  Publish();
}

}  // namespace qi::controllers
