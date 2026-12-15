#include "restart.h"

#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "abandonable_call.h"
#include "delivering_task.h"
#include "delivery.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/log/command_line.h"
#include "qi/log/log.h"
#include "qi/native/restart_event.h"
#include "qi/native/system_info.h"
#include "qi/services/busy.h"
#include "qi/services/launcher.h"
#include "qi/services/operation.h"
#include "qi/workers/operation.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

constexpr std::uint32_t kErrorProcessAborted = 1067;  // ERROR_PROCESS_ABORTED
constexpr std::uint32_t kErrorTimeout = 1460;         // ERROR_TIMEOUT

// The launch, on a thread of its own that the shutdown can leave behind: the administrator prompt
// ends only with an answer. ERROR_CANCELLED once `stop` is requested, with no prompt when that is
// before the thread makes the call, or after the shutdown began.
[[nodiscard]] Result<OwnedProcess> Launch(const ShellContext& context, const std::wstring& program,
                                          const std::vector<std::wstring>& arguments,
                                          const std::stop_token& stop) {
  const auto launch = std::make_shared<AbandonableCall<OwnedProcess>>(
      [launcher = context.launcher, path = program, joined = log::JoinArguments(arguments)] {
        return launcher->RunElevated(path, joined);
      },
      stop);
  const workers::OperationHandle thread = context.workers->DedicatedAbandonable(
      L"elevate", [launch](const std::stop_token& /*stop*/) { launch->Run(); });
  if (thread.status() == workers::OperationStatus::kRefused) {
    return std::unexpected(Error::Win32(kErrorCancelled, L"restart canceled"));
  }
  return launch->Wait();
}

// Worker: the event, the launch, the wait.
[[nodiscard]] Result<void> StartElevated(const ShellContext& context, const std::stop_token& stop) {
  const Result<std::wstring> program = native::ExecutablePath();
  if (!program) {
    return std::unexpected(program.error());
  }
  const Result<native::RestartEvent> event = native::RestartEvent::Create();
  if (!event) {
    return std::unexpected(event.error());
  }
  std::vector<std::wstring> arguments = context.arguments;
  arguments.emplace_back(log::kRestartEventOption);
  arguments.push_back(event->name());
  const Result<OwnedProcess> started = Launch(context, *program, arguments, stop);
  if (!started) {
    return std::unexpected(started.error());
  }
  switch (event->Wait(started->get(), context.restart_bound, stop)) {
    case native::RestartOutcome::kStarted:
      return {};
    case native::RestartOutcome::kExited:
      return std::unexpected(
          Error::Win32(kErrorProcessAborted, L"the elevated instance ended before its window"));
    case native::RestartOutcome::kStopped:
      return std::unexpected(Error::Win32(kErrorCancelled, L"restart canceled"));
    case native::RestartOutcome::kTimedOut:
      break;
  }
  return std::unexpected(
      Error::Win32(kErrorTimeout, std::format(L"no window of the elevated instance within {} ms",
                                              context.restart_bound.count())));
}

class ElevatedRestart final : public RestartService {
 public:
  explicit ElevatedRestart(ShellContext context) : context_(std::move(context)) {}

  // States its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket Restart(std::uint64_t generation, BusyGuard busy, Completion<void> done) override {
    return TicketOf(context_.workers->Submit(
        workers::Pool::kIo, L"restart elevated",
        DeliveringTask(std::make_unique<Delivery<void>>(
                           *context_.dispatcher, workers::TaskName(L"restart elevated result"),
                           generation, std::move(busy), Busy::kBusy, std::move(done)),
                       [context = context_](const std::stop_token& stop) {
                         Result<void> started = StartElevated(context, stop);
                         if (!started && !stop.stop_requested()) {
                           context.log->Write(LogLevel::kWarn, L"services",
                                              std::format(L"not restarted as administrator: {}",
                                                          started.error().ToString()));
                         }
                         return started;
                       })));
  }

 private:
  ShellContext context_;
};

}  // namespace

std::unique_ptr<RestartService> MakeRestartService(const ShellContext& context) {
  return std::make_unique<ElevatedRestart>(context);
}

}  // namespace qi::services::detail
