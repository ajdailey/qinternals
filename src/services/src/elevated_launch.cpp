#include "elevated_launch.h"

#include <expected>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <utility>

#include "delivery.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/services/launcher.h"
#include "qi/services/operation.h"

namespace qi::services::detail {

ElevatedLaunch::ElevatedLaunch(std::shared_ptr<Launcher> launcher, std::wstring program,
                               std::wstring arguments, std::stop_token stop)
    : launcher_(std::move(launcher)),
      program_(std::move(program)),
      arguments_(std::move(arguments)),
      stop_(std::move(stop)) {}

void ElevatedLaunch::Run() {
  if (stop_.stop_requested()) {
    return;  // Wait reads the same token.
  }
  try {
    Answer(launcher_->RunElevated(program_, arguments_));
  } catch (...) {
    Answer(std::unexpected(Error::Win32(kErrorInternal, CurrentExceptionText())));
    throw;
  }
}

Result<OwnedProcess> ElevatedLaunch::Wait() {
  std::unique_lock lock(mutex_);
  while (!answer_) {
    if (stop_.stop_requested()) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"restart canceled"));
    }
    static_cast<void>(answered_.wait_for(lock, kLaunchPoll));
  }
  return *std::move(answer_);
}

void ElevatedLaunch::Answer(Result<OwnedProcess> answer) {
  {
    const std::scoped_lock lock(mutex_);
    answer_ = std::move(answer);
  }
  answered_.notify_one();
}

}  // namespace qi::services::detail
