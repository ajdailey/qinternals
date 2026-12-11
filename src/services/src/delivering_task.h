#pragma once

#include <memory>
#include <stop_token>
#include <utility>

#include "delivery.h"
#include "qi/common/exception_text.h"
#include "qi/services/operation.h"
#include "qi/workers/operation.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {

// A Workers task that runs `work` and posts its Result through `delivery`. A `work` that throws
// posts the failure, then rethrows for the task wrapper to record and log; a task dropped unrun
// posts ERROR_CANCELLED (Delivery's destructor).
template <typename T, typename Work>
[[nodiscard]] workers::Task DeliveringTask(std::unique_ptr<Delivery<T>> delivery, Work work) {
  return [owned = std::move(delivery), run = std::move(work)](const std::stop_token& stop) {
    try {
      owned->Deliver(run(stop));
    } catch (...) {
      owned->Fail(CurrentExceptionText());
      throw;
    }
  };
}

[[nodiscard]] inline Ticket TicketOf(workers::OperationHandle handle) {
  return Ticket([operation = std::move(handle)] { operation.Cancel(); });
}

}  // namespace qi::services::detail
