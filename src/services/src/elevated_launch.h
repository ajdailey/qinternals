#pragma once

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>

#include "qi/common/expected.h"
#include "qi/services/launcher.h"

namespace qi::services::detail {

// One Launcher::RunElevated and its answer, shared by the thread that makes the call, which the
// administrator prompt can hold without end, and the task that waits for the answer and can give
// up once `stop`, the task's token, is requested. Each holds it by shared_ptr: a process handle
// that arrives after the task gave up closes with the last of them.
class ElevatedLaunch {
 public:
  ElevatedLaunch(std::shared_ptr<Launcher> launcher, std::wstring program, std::wstring arguments,
                 std::stop_token stop);

  // The calling thread: starts the program and keeps the answer; a throw is kept as an error and
  // rethrown. Does nothing once `stop` is requested. Call once.
  void Run();
  // The waiting task: the answer, or ERROR_CANCELLED once `stop` is requested, read every
  // kLaunchPoll. Call once.
  [[nodiscard]] Result<OwnedProcess> Wait();

 private:
  void Answer(Result<OwnedProcess> answer);

  std::shared_ptr<Launcher> launcher_;
  std::wstring program_;
  std::wstring arguments_;
  std::stop_token stop_;

  std::mutex mutex_;  // Guards answer_.
  std::condition_variable answered_;
  std::optional<Result<OwnedProcess>> answer_;
};
inline constexpr std::chrono::milliseconds kLaunchPoll{50};

}  // namespace qi::services::detail
