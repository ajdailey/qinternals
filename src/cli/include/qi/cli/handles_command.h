#pragma once

#include <functional>
#include <memory>
#include <string>

#include "qi/cli/handles_output.h"
#include "qi/controllers/handles_controller.h"
#include "qi/log/command_line.h"
#include "qi/services/handle_service.h"

namespace qi::cli {

// Writes one line; false when the write failed.
using LineWriter = std::function<bool(std::wstring line)>;

// Exit codes of qi handles.
inline constexpr int kHandlesOk = 0;
inline constexpr int kHandlesFailed = 1;  // The search failed or stopped, or a write failed.
inline constexpr int kHandlesUsage = 2;   // A refused pattern, as a refused command line.

// qi handles over a HandlesController: applies the arguments, runs one search and prints each row
// as its batch arrives, as text or CSV after a header line. Runs on the dispatcher thread of
// qi.exe, which also runs Finish once the dispatcher has stopped: after the search, or when a
// console event's shutdown closed it.
class HandlesCommand {
 public:
  HandlesCommand(log::HandlesArguments arguments, HandleTexts texts, LineWriter out,
                 LineWriter err);
  HandlesCommand(const HandlesCommand&) = delete;
  HandlesCommand& operator=(const HandlesCommand&) = delete;
  HandlesCommand(HandlesCommand&&) = delete;
  HandlesCommand& operator=(HandlesCommand&&) = delete;
  ~HandlesCommand();

  // Makes the controller over `service`, which outlives this object, and starts the search.
  // `finished` runs on this thread once, when the search ends or the pattern is refused.
  void Start(services::HandleService& service, std::function<void()> finished);
  // Stops the controller (HandlesController::Stop): its search is canceled and later results are
  // dropped. Idempotent.
  void Finish();

  [[nodiscard]] int exit_code() const noexcept { return exit_code_; }
  // Null before Start.
  [[nodiscard]] const controllers::HandlesController* controller() const noexcept {
    return controller_.get();
  }

 private:
  class Output;

  log::HandlesArguments arguments_;
  std::unique_ptr<Output> output_;
  std::unique_ptr<controllers::HandlesController> controller_;
  int exit_code_ = kHandlesFailed;
};

}  // namespace qi::cli
