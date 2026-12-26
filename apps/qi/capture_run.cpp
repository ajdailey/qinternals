#include "capture_run.h"

#include <wil/resource.h>

#include <memory>
#include <stop_token>
#include <string>
#include <utility>

#include "console_lines.h"
#include "qi/cli/capture_output.h"
#include "qi/common/expected.h"
#include "qi/etw/clean_stale.h"
#include "qi/log/command_line.h"
#include "qi/log/log.h"
#include "qi/native/console_control.h"
#include "qi/native/console_output.h"
#include "qi/native/elevation.h"
#include "qi/native/probes.h"
#include "qi/services/capture_service.h"
#include "qi/startup/startup.h"
#include "qi/workers/console_dispatcher.h"
#include "qi/workers/workers.h"

namespace qi::app {

bool CaptureRun::TakeEvent(native::ConsoleEvent event, workers::ConsoleDispatcher& dispatcher) {
  if ((event != native::ConsoleEvent::kCtrlC && event != native::ConsoleEvent::kCtrlBreak) ||
      first_ctrl_c.exchange(true)) {
    return false;
  }
  dispatcher.Post(L"capture interrupt", [this] {
    if (command) {
      command->Interrupt();
    } else {
      interrupted = true;
    }
  });
  return true;
}

int Capture(const log::CommandLine& command_line, log::Log& log, workers::Workers& workers,
            workers::ConsoleDispatcher& dispatcher, CaptureRun& run) {
  static_cast<void>(workers.Submit(
      workers::Pool::kIo, L"capture startup",
      [&command_line, &log, &workers, &dispatcher, &run](const std::stop_token& /*stop*/) {
        bool started = false;
        // Without a started capture nothing else closes the dispatcher: a failure or a throw does.
        const auto close = wil::scope_exit([&dispatcher, &started]() noexcept {
          if (!started) {
            try {
              dispatcher.Post(L"close", [&dispatcher] { dispatcher.Close(); });
            } catch (...) {
              dispatcher.Close();
            }
          }
        });
        static_cast<void>(
            startup::Start(command_line, log, kComponent, startup::LogFileSetting::kIgnore));
        const bool records = command_line.capture->load.empty();
        if (records) {
          etw::CleanStale(log);
        }
        Result<cli::CaptureTexts> texts = cli::LoadCaptureTexts();
        if (!texts) {
          static_cast<void>(WriteLine(native::StandardStream::kError,
                                      std::wstring(kStringMissing) + texts.error().ToString()));
          return;
        }
        // A load needs no right, no session and no probed interface.
        if (records) {
          run.debug_privilege = startup::EnableDebugPrivilege(log, kComponent);
          run.report = native::RunProbes();
        }
        // Unknown is not elevated: the note is only advice.
        const bool elevated = native::QueryElevation().value_or(native::Elevation{}).elevated;
        std::unique_ptr<services::CaptureService> service = services::MakeCaptureService(
            {.workers = &workers, .dispatcher = &dispatcher, .log = &log, .report = &run.report});
        dispatcher.Post(L"capture start", [&command_line, &dispatcher, &run, elevated,
                                           service = std::move(service),
                                           words = *std::move(texts)]() mutable {
          run.service = std::move(service);
          run.command.emplace(*command_line.capture, std::move(words), MessageWriter(), elevated);
          run.command->Start(*run.service, [&dispatcher] { dispatcher.Close(); });
          if (run.interrupted) {
            run.command->Interrupt();
          }
        });
        started = true;
      }));
  dispatcher.Run();
  if (!run.command) {
    return kExitFailure;
  }
  run.command->Finish();
  return run.command->exit_code();
}

}  // namespace qi::app
