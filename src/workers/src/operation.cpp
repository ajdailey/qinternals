#include "qi/workers/operation.h"

#include <mutex>
#include <utility>

#include "operation.h"

namespace qi::workers {

OperationHandle::OperationHandle(std::shared_ptr<detail::Operation> operation) noexcept
    : operation_(std::move(operation)) {}

void OperationHandle::Cancel() const noexcept { operation_->source.request_stop(); }

OperationStatus OperationHandle::status() const noexcept { return operation_->status.load(); }

std::optional<std::wstring> OperationHandle::failure() const {
  const std::scoped_lock lock(operation_->failure_mutex);
  return operation_->failure;
}

const std::wstring& OperationHandle::name() const noexcept { return operation_->name; }

}  // namespace qi::workers
