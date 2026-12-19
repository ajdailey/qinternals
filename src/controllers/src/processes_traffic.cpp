// ProcessesController's part of the counters session: when the Processes tab counts, for the
// Network column, and the traffic an arrangement reads.

#include <memory>

#include "qi/controllers/processes_controller.h"
#include "qi/services/busy.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/process_traffic.h"

namespace qi::controllers {

void ProcessesController::FollowTraffic() {
  if (started_ && !stopped() && visible_ && !minimized_ &&
      choice_.columns.Shows(snapshot::ProcessColumn::kNetwork)) {
    traffic_.Show(choice_.interval);
  } else {
    traffic_.Hide();
  }
}

std::shared_ptr<const snapshot::ProcessTraffic> ProcessesController::TrafficShown() const {
  const std::shared_ptr<const services::NetworkCounterTable>& table = traffic_.table();
  return table ? table->traffic : nullptr;
}

void ProcessesController::OnTraffic() {
  const bool shown = TrafficShown() != nullptr;
  if (shown && !traffic_shown_) {
    RequestArrangement(services::Busy::kContinuous);
  }
  traffic_shown_ = shown;
  Publish();
}

}  // namespace qi::controllers
