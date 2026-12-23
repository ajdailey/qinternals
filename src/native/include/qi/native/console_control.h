#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "qi/common/expected.h"

namespace qi::native {

// The console control events a console program receives. Windows sends kLogoff and kShutdown to
// services only (Documented, HandlerRoutine) and ends an interactive program without them.
enum class ConsoleEvent : std::uint8_t {
  kCtrlC,
  kCtrlBreak,
  kClose,
  kLogoff,
  kShutdown,
};

// Routes console control events to a handler while the object lives (SetConsoleCtrlHandler).
// The system calls the handler on a thread it creates for each event, so two events can run it
// at once. After the handler returns, the process continues on kCtrlC and kCtrlBreak and ends on
// the others. The handler catches and logs its own exceptions; one that escapes is dropped there,
// unlogged. The destructor removes the routine and waits for every running handler call. One
// object exists at a time.
class ConsoleControlHandler {
 public:
  using Handler = std::move_only_function<void(ConsoleEvent)>;

  // Fails with ERROR_ALREADY_REGISTERED while another object exists, or with the error of
  // SetConsoleCtrlHandler.
  [[nodiscard]] static Result<ConsoleControlHandler> Install(Handler handler);

  ConsoleControlHandler(ConsoleControlHandler&& other) noexcept;
  ConsoleControlHandler& operator=(ConsoleControlHandler&& other) = delete;
  ConsoleControlHandler(const ConsoleControlHandler&) = delete;
  ConsoleControlHandler& operator=(const ConsoleControlHandler&) = delete;
  ~ConsoleControlHandler();

 private:
  struct State;
  explicit ConsoleControlHandler(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

}  // namespace qi::native
