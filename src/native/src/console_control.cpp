#include "qi/native/console_control.h"

#include <windows.h>

#include <expected>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <utility>

#include "console_events.h"

namespace qi::native {

struct ConsoleControlHandler::State {
  Handler handler;
};

namespace {

// The installed handler. The routine holds `lock` shared while it calls the handler; removal
// takes it exclusively, so it waits for every running call.
struct Installed {
  std::shared_mutex lock;
  ConsoleControlHandler::Handler* handler = nullptr;
};

[[nodiscard]] Installed& TheInstalled() noexcept {
  static Installed installed;
  return installed;
}

BOOL WINAPI Routine(DWORD type) {
  const std::optional<ConsoleEvent> event = ConsoleEventFromControlType(type);
  if (!event) {
    return FALSE;
  }
  Installed& installed = TheInstalled();
  const std::shared_lock lock(installed.lock);
  if (installed.handler == nullptr) {
    return FALSE;
  }
  try {
    (*installed.handler)(*event);
  } catch (...) {
    // No exception leaves the system's thread; the event counts as handled.
    return TRUE;
  }
  return TRUE;
}

}  // namespace

std::optional<ConsoleEvent> ConsoleEventFromControlType(DWORD type) noexcept {
  switch (type) {
    case CTRL_C_EVENT:
      return ConsoleEvent::kCtrlC;
    case CTRL_BREAK_EVENT:
      return ConsoleEvent::kCtrlBreak;
    case CTRL_CLOSE_EVENT:
      return ConsoleEvent::kClose;
    case CTRL_LOGOFF_EVENT:
      return ConsoleEvent::kLogoff;
    case CTRL_SHUTDOWN_EVENT:
      return ConsoleEvent::kShutdown;
    default:
      return std::nullopt;
  }
}

Result<ConsoleControlHandler> ConsoleControlHandler::Install(Handler handler) {
  auto state = std::make_unique<State>(State{.handler = std::move(handler)});
  Installed& installed = TheInstalled();
  const std::scoped_lock lock(installed.lock);
  if (installed.handler != nullptr) {
    return std::unexpected(Error::Win32(ERROR_ALREADY_REGISTERED, L"ConsoleControlHandler"));
  }
  if (SetConsoleCtrlHandler(Routine, TRUE) == 0) {
    return std::unexpected(Error::Win32(GetLastError(), L"SetConsoleCtrlHandler"));
  }
  installed.handler = &state->handler;
  return ConsoleControlHandler(std::move(state));
}

ConsoleControlHandler::ConsoleControlHandler(std::unique_ptr<State> state) noexcept
    : state_(std::move(state)) {}

ConsoleControlHandler::ConsoleControlHandler(ConsoleControlHandler&& other) noexcept = default;

ConsoleControlHandler::~ConsoleControlHandler() {
  if (!state_) {
    return;
  }
  SetConsoleCtrlHandler(Routine, FALSE);
  Installed& installed = TheInstalled();
  const std::scoped_lock lock(installed.lock);
  installed.handler = nullptr;
}

}  // namespace qi::native
