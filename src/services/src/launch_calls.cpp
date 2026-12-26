#include "launch_calls.h"

#include <atomic>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <utility>

#include "abandonable_call.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/services/launcher.h"
#include "qi/services/operation.h"
#include "qi/workers/operation.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

constexpr std::uint32_t kErrorBusy = 170;  // ERROR_BUSY

}  // namespace

LaunchCalls::LaunchCalls(workers::Workers& workers, std::shared_ptr<Launcher> launcher)
    : workers_(&workers), launcher_(std::move(launcher)) {}

Result<void> LaunchCalls::Open(const std::wstring& target, const std::stop_token& stop) const {
  // Shared, so that the closure copies without a throw.
  return Make([shared = std::make_shared<const std::wstring>(target)](
                  Launcher& launcher) { return launcher.Open(*shared); },
              stop);
}

Result<void> LaunchCalls::ShowInFolder(const std::wstring& path,
                                       const std::stop_token& stop) const {
  return Make([shared = std::make_shared<const std::wstring>(path)](
                  Launcher& launcher) { return launcher.ShowInFolder(*shared); },
              stop);
}

Result<void> LaunchCalls::Make(std::function<Result<void>(Launcher&)> call,
                               const std::stop_token& stop) const {
  if (running_->exchange(true)) {
    return std::unexpected(Error::Win32(kErrorBusy, L"an earlier folder or link is still opening"));
  }
  // Cleared once the call has returned or will never be made.
  std::shared_ptr<void> claim(nullptr,
                              [running = running_](void* /*none*/) { running->store(false); });
  const auto shared =
      std::make_shared<AbandonableCall<void>>([launcher = launcher_, made = std::move(call),
                                               held = std::move(claim)] { return made(*launcher); },
                                              stop);
  const workers::OperationHandle thread = workers_->DedicatedAbandonable(
      L"launch", [shared](const std::stop_token& /*stop*/) { shared->Run(); });
  if (thread.status() == workers::OperationStatus::kRefused) {
    return std::unexpected(Error::Win32(kErrorCancelled, L"open canceled"));
  }
  return shared->Wait();
}

}  // namespace qi::services::detail
