#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "qi/capture/capture.h"
#include "qi/capture/known_process.h"
#include "qi/common/expected.h"
#include "qi/native/performance_clock.h"
#include "qi/native/process_command_line.h"
#include "qi/native/processes.h"
#include "qi/native/system_calls.h"
#include "qi/workers/process_reads.h"

namespace qi::capture {

CaptureEnvironment SystemCaptureEnvironment(std::shared_ptr<workers::ProcessReads> reads) {
  return {.clock = native::QueryPerformanceClock,
          .now = native::PerformanceCounterNow,
          .read_command_line =
              [reads = std::move(reads)](std::uint32_t pid) -> std::optional<RunningCommandLine> {
            const Result<native::ProcessHandle> process =
                native::ProcessHandle::Open(pid, native::ProcessAccess::kQueryLimited);
            if (!process) {
              return std::nullopt;
            }
            const Result<native::ProcessTimes> times = process->Times();
            if (!times) {
              return std::nullopt;
            }
            std::optional<RunningCommandLine> whole;
            const Result<void> run = reads->Run(
                {.pid = pid, .create_time = times->create},
                [&](const native::SystemCalls& calls) {
                  if (Result<std::wstring> line = native::QueryCommandLine(*process, calls)) {
                    whole =
                        RunningCommandLine{.create_time = times->create, .text = *std::move(line)};
                  }
                },
                {});
            return run ? std::move(whole) : std::nullopt;
          }};
}

}  // namespace qi::capture
