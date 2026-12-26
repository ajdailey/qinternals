#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "qi/capture/capture.h"
#include "qi/capture/known_process.h"
#include "qi/common/expected.h"
#include "qi/native/performance_clock.h"
#include "qi/native/process_command_line.h"
#include "qi/native/processes.h"

namespace qi::capture {

CaptureEnvironment SystemCaptureEnvironment() {
  return {.clock = native::QueryPerformanceClock,
          .now = native::PerformanceCounterNow,
          .read_command_line = [](std::uint32_t pid) -> std::optional<RunningCommandLine> {
            const Result<native::ProcessHandle> process =
                native::ProcessHandle::Open(pid, native::ProcessAccess::kQueryLimited);
            if (!process) {
              return std::nullopt;
            }
            const Result<native::ProcessTimes> times = process->Times();
            Result<std::wstring> line = native::QueryCommandLine(*process);
            if (!times || !line) {
              return std::nullopt;
            }
            return RunningCommandLine{.create_time = times->create, .text = *std::move(line)};
          }};
}

}  // namespace qi::capture
