#pragma once

#include <functional>
#include <span>
#include <string_view>

// qinternals.exe on the calling thread, the UI thread: the command line, the early symbol session,
// start-up on a worker, the main window and its message loop, then the ordered shutdown.
// `arguments` is the command line without the program; `show` is wWinMain's show command.
// `starting`, set by tests only, runs on the start-up worker after SeDebugPrivilege is enabled and
// before any other start-up work; a throw fails the start-up.
// Returns the exit code: 0 once the main window opened, 2 for a refused command line, and 1 when no
// window opened. The reason for 1 is logged at ERROR and written to stderr when the parent
// redirected one. An exception before the message loop (no thread for the log writer or the
// start-up, no dispatcher window) leaves this function, and the process ends as a crash.
[[nodiscard]] int RunProgram(std::span<const std::wstring_view> arguments, int show,
                             const std::function<void()>& starting = {});
