#include "qi/cli/capture_command.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "qi/cli/capture_output.h"
#include "qi/cli/handles_command.h"
#include "qi/controllers/capture_controller.h"
#include "qi/log/command_line.h"
#include "qi/services/capture_service.h"

namespace qi::cli {
namespace {

using controllers::ExportStatus;
using services::CaptureStatus;

constexpr std::chrono::seconds kProgressPeriod{10};

}  // namespace

// The console view: prints what is new in each state and gives the controller its next command.
class CaptureCommand::Output final : public controllers::CaptureView {
 public:
  Output(CaptureTexts texts, LineWriter err, const log::CaptureArguments& arguments)
      : texts_(std::move(texts)),
        err_(std::move(err)),
        path_(arguments.output),
        load_(arguments.load),
        seconds_(arguments.seconds) {}

  void ShowCaptureState(const controllers::CaptureState& state) override {
    if (done_) {
      return;
    }
    if (settled_) {
      ShowExport(state.exported);
      return;
    }
    if (!load_.empty()) {
      ShowLoad(state);
      return;
    }
    // A failure before anything was recorded is the start's, whatever the capture shows.
    if (!recorded_ && !state.failure.text.empty()) {
      Print(CaptureStartFailure(state.failure, state.capture.file_refused, path_, texts_));
      End(false);
      return;
    }
    switch (state.capture.status) {
      case CaptureStatus::kStarting:
        starting_ = true;
        return;
      case CaptureStatus::kStopping:
        return;
      case CaptureStatus::kRunning:
      case CaptureStatus::kEnded:
        ShowRecording(state.capture);
        break;
      case CaptureStatus::kStopped:
        if (starting_ && !recorded_) {
          Print(texts_.canceled);
          End(false);
          return;
        }
        break;
    }
    // Export is enabled once no start and no stop is in flight; a running capture then has a
    // failure only when its stop failed.
    const bool over =
        state.capture.status != CaptureStatus::kRunning || !state.failure.text.empty();
    if (recorded_ && over && state.enablement.enabled(controllers::CaptureCommand::kExport)) {
      Settle(state);
    }
  }

  // Before the load.
  void SayNoRightsNeeded() const { Print(texts_.load_elevated); }

  void SetController(controllers::CaptureController& controller, std::function<void()> finished) {
    controller_ = &controller;
    finished_ = std::move(finished);
  }

  void Interrupt() {
    if (settled_ && !done_) {
      Print(texts_.cancel_hint);
      return;
    }
    if (load_.empty()) {
      controller_->StopCapture();
    } else {
      controller_->CancelLoad();
    }
  }

  // Prints no state from here on.
  void Close() {
    if (!std::exchange(done_, true) && recorded_ && !path_.empty()) {
      Print(CaptureLine(texts_.not_written, path_));
    }
  }
  [[nodiscard]] bool complete() const noexcept { return complete_; }

 private:
  void Print(std::wstring line) const {
    // The messages are not the result: a failed write to stderr changes no exit code.
    static_cast<void>(err_(std::move(line)));
  }

  void ShowRecording(const services::CaptureUpdate& capture) {
    if (!std::exchange(recorded_, true)) {
      Print(CaptureStarted(seconds_, texts_));
      if (capture.costly == services::CostlyRows::kUnavailable) {
        Print(CaptureLine(texts_.costly_unavailable, capture.costly_reason));
      }
    }
    if (capture.status != CaptureStatus::kRunning) {
      return;
    }
    if (capture.elapsed >= next_progress_) {
      next_progress_ = capture.elapsed + kProgressPeriod;
      Print(CaptureProgress(capture, texts_));
    }
    if (seconds_ != 0 && capture.elapsed >= std::chrono::seconds(seconds_)) {
      controller_->StopCapture();
    }
  }

  // The load's end: the counts of the file's recording, or why there are none.
  void ShowLoad(const controllers::CaptureState& state) {
    if (state.loading) {
      if (!std::exchange(starting_, true)) {
        Print(CaptureLine(texts_.reading, load_));
      }
      return;
    }
    if (!starting_) {
      return;
    }
    if (!state.failure.text.empty()) {
      Print(state.capture.file_refused ? CaptureExportFailure(state.failure, path_, texts_)
                                       : CaptureLoadFailure(state.failure, load_, texts_));
      End(false);
      return;
    }
    if (!state.enablement.enabled(controllers::CaptureCommand::kExport)) {
      Print(CaptureLine(texts_.load_canceled, load_));
      End(false);
      return;
    }
    recorded_ = true;
    if (state.capture.costly == services::CostlyRows::kUnavailable) {
      Print(CaptureLine(texts_.costly_unavailable, state.capture.costly_reason));
    }
    Settle(state);
  }

  // The recording is over: what it holds, what it misses, then the file.
  void Settle(const controllers::CaptureState& state) {
    settled_ = true;
    const services::CaptureUpdate& capture = state.capture;
    if (!state.failure.text.empty()) {
      Print(CaptureLine(texts_.stop_failed, state.failure.text));
    } else if (capture.ended) {
      Print(CaptureLine(texts_.ended, capture.reason));
    } else if (!capture.complete) {
      Print(CaptureLine(texts_.incomplete, capture.reason));
    }
    Print(CaptureCounts(capture, texts_));
    if (capture.discarded > 0) {
      Print(CaptureDiscarded(capture, texts_));
    }
    if (LostAny(capture.losses)) {
      Print(CaptureLossLine(capture.losses, texts_));
    }
    if (path_.empty()) {
      End(true);
      return;
    }
    Print(CaptureLine(texts_.writing, path_));
    controller_->ExportCapture(path_);
  }

  void ShowExport(const controllers::ExportState& exported) {
    switch (exported.status) {
      case ExportStatus::kNone:
      case ExportStatus::kWriting:
        return;
      case ExportStatus::kWritten:
        if (exported.path != path_) {
          Print(CaptureLine(exported.held ? texts_.held : texts_.kept, path_, exported.path));
        }
        Print(CaptureWritten(exported.progress.written, exported.path, texts_));
        End(true);
        return;
      case ExportStatus::kCanceled:
        Print(CaptureLine(texts_.not_written, path_));
        break;
      case ExportStatus::kFailed:
        Print(CaptureExportFailure(exported.failure, path_, texts_));
        break;
    }
    End(false);
  }

  void End(bool complete) {
    done_ = true;
    complete_ = complete;
    if (finished_) {
      finished_();
    }
  }

  CaptureTexts texts_;
  LineWriter err_;
  std::wstring path_;
  std::wstring load_;  // Empty for a recording.
  std::uint32_t seconds_;
  controllers::CaptureController* controller_ = nullptr;
  std::function<void()> finished_;
  std::chrono::milliseconds next_progress_ = kProgressPeriod;
  bool starting_ = false;  // Or loading.
  bool recorded_ = false;  // Recording has started, or the file is read.
  bool settled_ = false;   // It is over, and its counts have printed.
  bool done_ = false;
  bool complete_ = false;
};

CaptureCommand::CaptureCommand(log::CaptureArguments arguments, CaptureTexts texts, LineWriter err,
                               bool elevated)
    : arguments_(std::move(arguments)),
      elevated_(elevated),
      output_(std::make_unique<Output>(std::move(texts), std::move(err), arguments_)) {}

CaptureCommand::~CaptureCommand() { Finish(); }

void CaptureCommand::Start(services::CaptureService& service, std::function<void()> finished) {
  controller_ = std::make_unique<controllers::CaptureController>(service, *output_);
  output_->SetController(*controller_, std::move(finished));
  controller_->Start();
  if (!arguments_.load.empty()) {
    if (elevated_) {
      output_->SayNoRightsNeeded();
    }
    controller_->LoadCapture({.file = arguments_.load, .output = arguments_.output});
    return;
  }
  controller_->StartCapture(
      {.stacks = !arguments_.no_stacks, .costly = arguments_.costly, .file = arguments_.output});
}

void CaptureCommand::Interrupt() {
  if (controller_) {
    output_->Interrupt();
  }
}

void CaptureCommand::Finish() {
  if (!controller_) {
    return;
  }
  output_->Close();
  controller_->Stop();
  exit_code_ = output_->complete() ? kHandlesOk : kHandlesFailed;
}

}  // namespace qi::cli
