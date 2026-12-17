#pragma once

#include <functional>
#include <memory>
#include <string>

#include "qi/cli/handles_command.h"
#include "qi/cli/modules_output.h"
#include "qi/controllers/modules_controller.h"
#include "qi/log/command_line.h"
#include "qi/services/module_service.h"

namespace qi::cli {

// qi modules over a ModulesController: applies the arguments, runs one search and prints its rows,
// as text or CSV after a header line, with the facts of their files under -s and -u, then each
// process whose regions could not be read on stderr. Exit codes as qi handles (kHandlesOk,
// kHandlesFailed, kHandlesUsage). Runs on the dispatcher thread of qi.exe, which also runs Finish
// once the dispatcher has stopped.
class ModulesCommand {
 public:
  ModulesCommand(log::ModulesArguments arguments, ModuleTexts texts, LineWriter out,
                 LineWriter err);
  ModulesCommand(const ModulesCommand&) = delete;
  ModulesCommand& operator=(const ModulesCommand&) = delete;
  ModulesCommand(ModulesCommand&&) = delete;
  ModulesCommand& operator=(ModulesCommand&&) = delete;
  ~ModulesCommand();

  // Makes the controller over `service`, which outlives this object, and starts the search.
  // `finished` runs on this thread once, when the search ends or the pattern is refused.
  void Start(services::ModuleService& service, std::function<void()> finished);
  // Stops the controller (ModulesController::Stop). Idempotent.
  void Finish();

  [[nodiscard]] int exit_code() const noexcept { return exit_code_; }
  // Null before Start.
  [[nodiscard]] const controllers::ModulesController* controller() const noexcept {
    return controller_.get();
  }

 private:
  class Output;

  log::ModulesArguments arguments_;
  std::unique_ptr<Output> output_;
  std::unique_ptr<controllers::ModulesController> controller_;
  int exit_code_ = kHandlesFailed;
};

}  // namespace qi::cli
