#pragma once

#include <functional>
#include <memory>

#include "qi/cli/capture_output.h"
#include "qi/cli/handles_command.h"
#include "qi/controllers/capture_controller.h"
#include "qi/log/command_line.h"
#include "qi/services/capture_service.h"

namespace qi::cli {

// qi capture over a CaptureController: records until Interrupt, --seconds or the capture's own end,
// then writes the -o file; or reads the --load file in place of recording. Every message goes to
// `err`: when recording has started, the counts every 10 s and at the end, and what is missing.
// Exit codes as qi handles: kHandlesFailed when nothing was recorded or read or the file was not
// written; an incomplete recording is said in words. Runs on the dispatcher thread of qi.exe, which
// also runs Finish once the dispatcher has stopped.
class CaptureCommand {
 public:
  // `elevated`: the process has administrator rights. A load then says that it needs none.
  CaptureCommand(log::CaptureArguments arguments, CaptureTexts texts, LineWriter err,
                 bool elevated);
  CaptureCommand(const CaptureCommand&) = delete;
  CaptureCommand& operator=(const CaptureCommand&) = delete;
  CaptureCommand(CaptureCommand&&) = delete;
  CaptureCommand& operator=(CaptureCommand&&) = delete;
  ~CaptureCommand();

  // Makes the controller over `service`, which outlives this object, and starts the capture or the
  // load. `finished` runs on this thread once, when the counts have printed or the start or load
  // failed.
  void Start(services::CaptureService& service, std::function<void()> finished);
  // The first Ctrl+C: ends the recording and lets the file be written, or cancels a start or a
  // load.
  void Interrupt();
  // Stops the controller (CaptureController::Stop), and says so when that leaves the -o file
  // unwritten. Idempotent.
  void Finish();

  [[nodiscard]] int exit_code() const noexcept { return exit_code_; }
  // Null before Start.
  [[nodiscard]] const controllers::CaptureController* controller() const noexcept {
    return controller_.get();
  }

 private:
  class Output;

  log::CaptureArguments arguments_;
  bool elevated_;
  std::unique_ptr<Output> output_;
  std::unique_ptr<controllers::CaptureController> controller_;
  int exit_code_ = kHandlesFailed;
};

}  // namespace qi::cli
