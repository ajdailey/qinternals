// The stall file of a traced GUI lane. With QI_GUI_STALLS=<path> in the environment, GuiTest
// marks the steady clock at set-up and, at tear-down, appends to <path> the mark, each stall
// instead of failing on it, and each GDI count that moved; scripts/gui_stalls.py places them in
// the lane's WPR trace, subtracts the UI thread's GPU waits outside each stall's left-out spans
// (Stall::shows) and lists the GDI objects whose ownership changed in each drift's span. Each
// line is tab-separated ASCII, times in steady-clock (QPC) microseconds:
//
//   mark   <test> <pid> <ui tid> <mark start> <mark end>
//   stall  <test> <pid> <ui tid> <task> <start> <end> <left-out us> <spans: start-end,... or ->
//   gdi    <test> <pid> <ui tid> <guard> <reading> <delta>

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

#include "qi/ui/win32_dispatcher.h"

namespace qi::ui::test {

// The clock mark: a 30 ms Sleep on the UI thread, which the trace shows as a switch-in under
// KeDelayExecutionThread, and its start and end on the steady clock.
struct ClockMark {
  Stall::Clock::time_point start;
  Stall::Clock::time_point end;
};

// A GDI count that moved: the guard's time, the failing reading's time and the delta.
struct GdiDrift {
  Stall::Clock::time_point guard;
  Stall::Clock::time_point reading;
  std::int64_t delta = 0;
};

// QI_GUI_STALLS; none when unset or empty.
[[nodiscard]] std::optional<std::filesystem::path> StallFile();
// Sleeps 30 ms on the calling thread and returns the mark.
[[nodiscard]] ClockMark MarkClock();
// `time` in steady-clock microseconds.
[[nodiscard]] std::int64_t Microseconds(Stall::Clock::time_point time);
// Appends the running test's mark line and one line per stall and per drift, for this process and
// thread; false when the file was not written.
[[nodiscard]] bool AppendStalls(const std::filesystem::path& file, const ClockMark& mark,
                                const std::vector<Stall>& stalls,
                                const std::vector<GdiDrift>& drifts);

}  // namespace qi::ui::test
