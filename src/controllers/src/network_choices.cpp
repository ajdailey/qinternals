// NetworkController's choices: Resolve Addresses, the columns, the sort and the pause the view
// forwards, and the notice of tables a snapshot could not read.

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include "qi/controllers/network_controller.h"
#include "qi/controllers/notice.h"
#include "qi/services/busy.h"
#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/network_columns.h"

namespace qi::controllers {

void NetworkController::SetResolve(bool resolve) {
  if (!Enabled(NetworkCommand::kResolve) || resolve == resolve_) {
    return;
  }
  choices_.SaveResolve(resolve);  // First: a throw leaves the choice as it was.
  resolve_ = resolve;
  if (resolve_) {
    RequestNames();
  } else {
    CancelNames();
  }
  Publish();
}

void NetworkController::SetColumns(const snapshot::NetworkLayout& columns) {
  if (!Enabled(NetworkCommand::kColumns) || columns == columns_) {
    return;
  }
  choices_.SaveNetworkColumns(columns, order_);
  columns_ = columns;
  Publish();
}

void NetworkController::SortBy(snapshot::NetworkColumn column) {
  if (!Enabled(NetworkCommand::kSort)) {
    return;
  }
  const bool same = order_ && order_->column == column;
  const services::NetworkOrder order{.column = column, .descending = same && !order_->descending};
  choices_.SaveNetworkColumns(columns_, order);
  order_ = order;
  if (!pair_) {
    pair_ = newest_;  // Shown again while paused, as SetFilter arranges.
  }
  RequestArrangement(services::Busy::kBusy);
  Publish();
}

void NetworkController::SetUpdates(UpdateMode updates) {
  if (stopped() || updates == updates_) {
    return;
  }
  updates_ = updates;
  counters_.SetPaused(updates_ == UpdateMode::kPaused);
  Offer(newest_, false);
  Publish();
}

void NetworkController::NoteFailures() {
  std::vector<snapshot::EndpointFamily> failed;
  for (const snapshot::FamilyFailure& failure : shown_->failures) {
    failed.push_back(failure.family);
  }
  std::ranges::sort(failed);
  if (failed == failed_) {
    return;
  }
  failed_ = failed;
  if (!shown_->failures.empty()) {
    notices_.Notify(NoticeKind::kNetworkTableFailed, shown_->failures.front().error.ToString(),
                    true);
  }
}

}  // namespace qi::controllers
