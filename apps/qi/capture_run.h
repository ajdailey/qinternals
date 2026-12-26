#pragma once

#include <atomic>
#include <memory>
#include <optional>

#include "qi/cli/capture_command.h"
#include "qi/log/command_line.h"
#include "qi/log/log.h"
#include "qi/native/console_control.h"
#include "qi/native/probes.h"
#include "qi/native/scoped_privilege.h"
#include "qi/services/capture_service.h"
#include "qi/workers/console_dispatcher.h"
#include "qi/workers/workers.h"

namespace qi::app {

// What qi capture keeps until the workers' join, and its part of a console event.
struct CaptureRun {
  std::optional<native::ScopedPrivilege> debug_privilege;
  native::ProbeReport report;
  std::unique_ptr<services::CaptureService> service;
  std::optional<cli::CaptureCommand> command;
  bool interrupted = false;               // Before `command` was made. Dispatcher thread.
  std::atomic<bool> first_ctrl_c{false};  // It came.

  // True for the first Ctrl+C or Ctrl+Break, which ends the recording through `dispatcher`; the
  // caller shuts down for every other event. Called on the system's handler thread.
  [[nodiscard]] bool TakeEvent(native::ConsoleEvent event, workers::ConsoleDispatcher& dispatcher);
};

// Runs qi capture: the start-up and the service on a worker, for a recording also the stale session
// cleanup, SeDebugPrivilege and the probes; then the capture on this thread until it has printed,
// or a console event's shutdown closes the dispatcher. The exit code.
[[nodiscard]] int Capture(const log::CommandLine& command_line, log::Log& log,
                          workers::Workers& workers, workers::ConsoleDispatcher& dispatcher,
                          CaptureRun& run);

}  // namespace qi::app
