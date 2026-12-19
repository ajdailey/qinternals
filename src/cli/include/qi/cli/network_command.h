#pragma once

#include <functional>
#include <memory>

#include "qi/cli/handles_command.h"
#include "qi/cli/network_output.h"
#include "qi/controllers/network_controller.h"
#include "qi/log/command_line.h"
#include "qi/services/network_service.h"

namespace qi::cli {

// qi network over a NetworkController: takes one endpoint snapshot, filtered by -p, and prints its
// rows as text or as CSV after a header line, once each remote address has its name or its lookup
// was abandoned (none with -n); then each table that could not be read on stderr. Exit codes as
// qi handles (kHandlesOk, kHandlesFailed); a table that could not be read exits kHandlesFailed.
// Runs on the dispatcher thread of qi.exe, which also runs Finish once the dispatcher has stopped.
class NetworkCommand {
 public:
  NetworkCommand(log::NetworkArguments arguments, NetworkTexts texts, LineWriter out,
                 LineWriter err);
  NetworkCommand(const NetworkCommand&) = delete;
  NetworkCommand& operator=(const NetworkCommand&) = delete;
  NetworkCommand(NetworkCommand&&) = delete;
  NetworkCommand& operator=(NetworkCommand&&) = delete;
  ~NetworkCommand();

  // Makes the controller over `service`, which outlives this object, and takes the snapshot.
  // `finished` runs on this thread once, when the rows have printed or the snapshot or its
  // arrangement failed.
  void Start(services::NetworkService& service, std::function<void()> finished);
  // Stops the controller (NetworkController::Stop). Idempotent.
  void Finish();

  [[nodiscard]] int exit_code() const noexcept { return exit_code_; }
  // Null before Start.
  [[nodiscard]] const controllers::NetworkController* controller() const noexcept {
    return controller_.get();
  }

 private:
  class Output;

  log::NetworkArguments arguments_;
  std::unique_ptr<Output> output_;
  std::unique_ptr<controllers::NetworkController> controller_;
  int exit_code_ = kHandlesFailed;
};

}  // namespace qi::cli
