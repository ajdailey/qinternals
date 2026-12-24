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
}

std::shared_ptr<const snapshot::ProcessTraffic> ProcessesController::TrafficShown() const {
  const std::shared_ptr<const services::NetworkCounterTable>& table = traffic_.table();
  return table ? table->traffic : nullptr;
}

void ProcessesController::OnCounters() {
  if (!toggling_) {
    ArrangeNewRates();
    Publish();
  }
}

ProcessesController::RatedSessions ProcessesController::RatesShown() const {
  return {.traffic = HasRates(TrafficShown()) ? traffic_.session() : 0,
          .disk = HasRates(disk_.table()) ? disk_.session() : 0};
}

void ProcessesController::ArrangeNewRates() {
  const RatedSessions rates = RatesShown();
  if ((rates.traffic != 0 && rates.traffic != arranged_rates_.traffic) ||
      (rates.disk != 0 && rates.disk != arranged_rates_.disk)) {
    RequestArrangement(services::Busy::kContinuous);
  }
}

}  // namespace qi::controllers
