#pragma once

#include <chrono>
#include <cstdint>
#include <stop_token>
#include <string>
#include <string_view>

#include "qi/common/expected.h"

namespace qi::native {

// How RestartEvent::Wait ended.
enum class RestartOutcome : std::uint8_t {
  kStarted,   // The new instance set the event.
  kExited,    // Its process ended first.
  kTimedOut,  // Neither, within the bound.
  kStopped,   // Stop was requested.
};

// The event an instance of the program waits on while it starts another one elevated: the new
// instance sets it once its window shows (SignalRestart). It lives in the session's namespace
// (Local\\) under a random name, which the new instance gets on its command line.
//
// The new instance can run as another user (a standard user's prompt takes an administrator's
// account), which the default security descriptor shuts out: this one lets the Administrators group
// set the event and grants nothing else. Its owner, this program's user, can still change the
// descriptor, so a process of that user can set the event early: this instance then closes before
// the other one shows. Nothing is read through the event.
class RestartEvent {
 public:
  [[nodiscard]] static Result<RestartEvent> Create();

  RestartEvent(RestartEvent&& other) noexcept;
  RestartEvent& operator=(RestartEvent&& other) noexcept;
  RestartEvent(const RestartEvent&) = delete;
  RestartEvent& operator=(const RestartEvent&) = delete;
  ~RestartEvent();

  // 32 hexadecimal digits: the argument of SignalRestart.
  [[nodiscard]] const std::wstring& name() const noexcept { return name_; }
  // Waits at most `bound` for the event or the end of `process` (a HANDLE with SYNCHRONIZE, or null
  // for none), reading `stop` every kRestartPoll. Blocks: call it on a worker.
  [[nodiscard]] RestartOutcome Wait(void* process, std::chrono::milliseconds bound,
                                    const std::stop_token& stop) const;

 private:
  RestartEvent(void* handle, std::wstring name) noexcept;

  void* handle_;  // Null after a move.
  std::wstring name_;
};
inline constexpr std::chrono::milliseconds kRestartPoll{50};

// Sets the event RestartEvent::Create named `name` and closes it. Fails with ERROR_INVALID_NAME for
// anything but 32 hexadecimal digits, and with OpenEventW's error for an event that is gone or not
// open to this user; nothing is waited for. An elevated process takes `name` from a command line
// any process of the user can write, so it can be led to set another event only by a link planted
// under this exact name.
[[nodiscard]] Result<void> SignalRestart(std::wstring_view name);

}  // namespace qi::native
