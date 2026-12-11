#pragma once

#include <atomic>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>

#include "qi/workers/operation.h"

namespace qi::workers::detail {

// Requests a stop on an operation's own source; registered on the Workers stop token.
struct ForwardStop {
  std::stop_source* source;
  void operator()() const noexcept { source->request_stop(); }
};

// The state an OperationHandle shares: a stop source that the Workers token also stops, the
// status, and the failure text.
struct Operation {
  Operation(std::wstring operation_name, const std::stop_token& workers_stop)
      : name(std::move(operation_name)), forward(workers_stop, ForwardStop{&source}) {}
  Operation(const Operation&) = delete;
  Operation& operator=(const Operation&) = delete;
  Operation(Operation&&) = delete;
  Operation& operator=(Operation&&) = delete;
  ~Operation() = default;

  const std::wstring name;
  std::stop_source source;
  std::stop_callback<ForwardStop> forward;
  std::atomic<OperationStatus> status{OperationStatus::kQueued};
  std::mutex failure_mutex;
  std::optional<std::wstring> failure;
};

}  // namespace qi::workers::detail
