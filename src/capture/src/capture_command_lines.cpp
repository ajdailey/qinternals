// The capture's reads of the command lines the kernel's records cut.

#include <algorithm>
#include <chrono>
#include <memory>
#include <stop_token>

#include "capture_run.h"
#include "command_line_reads.h"
#include "merger.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

using std::chrono::milliseconds;

// How long a stop waits for the command lines still being read: twice the deadline of one.
constexpr milliseconds kStopWait{500};

}  // namespace

std::shared_ptr<detail::CommandLineReads> Capture::Shared::CommandLines() const {
  if (!environment.read_command_line) {
    return nullptr;
  }
  // The task shares the reads, not the capture: one that waits can outlast it.
  return std::make_shared<detail::CommandLineReads>(
      environment.read_command_line,
      [workers = workers](const std::shared_ptr<detail::CommandLineReads>& reads) {
        static_cast<void>(
            workers->Submit(workers::Pool::kIo, L"capture command lines",
                            [reads](const std::stop_token& stop) { reads->Drain(stop); }));
      });
}

void Capture::Shared::AwaitCommandLines(const Run& run, detail::Merger& merger,
                                        const Orders& ordered, const std::stop_token& stop) const {
  if (!run.command_lines) {
    return;
  }
  const auto left =
      std::chrono::duration_cast<milliseconds>(ordered.deadline - environment.stop_clock());
  run.command_lines->Wait(std::clamp(left, milliseconds{0}, kStopWait), stop);
  merger.TakeCommandLines();
}

}  // namespace qi::capture
