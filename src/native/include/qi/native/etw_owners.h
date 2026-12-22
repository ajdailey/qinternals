#pragma once

#include <cstdint>
#include <string>

#include "qi/common/expected.h"

namespace qi::native {

namespace detail {
struct EtwOwnerAccess;
}  // namespace detail

// A session's loss counters (EVENT_TRACE_PROPERTIES, from a ControlTraceW query or stop).
struct EtwLosses {
  std::uint32_t events_lost = 0;
  std::uint32_t real_time_buffers_lost = 0;
};

// Owns an ETW controller session (StartTraceW). The destructor stops it with
// ControlTraceW(EVENT_TRACE_CONTROL_STOP), by handle and, when that fails, by name: a real-time
// session otherwise outlives the process. Handle 0 means no session.
class EtwSession {
 public:
  EtwSession() noexcept = default;
  EtwSession(EtwSession&& other) noexcept;
  EtwSession& operator=(EtwSession&& other) noexcept;
  EtwSession(const EtwSession&) = delete;
  EtwSession& operator=(const EtwSession&) = delete;
  ~EtwSession();

  [[nodiscard]] bool IsOpen() const noexcept { return handle_ != 0; }
  [[nodiscard]] std::uint64_t handle() const noexcept { return handle_; }
  [[nodiscard]] const std::wstring& name() const noexcept { return name_; }

  // ControlTraceW(EVENT_TRACE_CONTROL_STOP) by handle, with the counters the call returns.
  // ERROR_WMI_INSTANCE_NOT_FOUND when the session no longer runs. After either, this object holds
  // no session; after any other failure it still does, and StopByName or the destructor stops it
  // again. Without a session: no losses.
  [[nodiscard]] Result<EtwLosses> Stop();
  // The same call by the session's name, for a session Stop failed on. It releases the session as
  // Stop does, so no later stop uses a handle ETW may have given to another session.
  [[nodiscard]] Result<void> StopByName();

 private:
  friend struct detail::EtwOwnerAccess;
  EtwSession(std::uint64_t handle, std::wstring name) noexcept;
  void Close() noexcept;

  std::uint64_t handle_ = 0;
  std::wstring name_;
};

// Owns an ETW consumer handle (OpenTraceW). The destructor calls CloseTrace, which also ends a
// ProcessTrace call blocked on it. OpenTraceW fails with INVALID_PROCESSTRACE_HANDLE, all bits
// set on 64-bit Windows, not 0.
class EtwTrace {
 public:
  static constexpr std::uint64_t kInvalid = ~std::uint64_t{0};

  EtwTrace() noexcept = default;
  EtwTrace(EtwTrace&& other) noexcept;
  EtwTrace& operator=(EtwTrace&& other) noexcept;
  EtwTrace(const EtwTrace&) = delete;
  EtwTrace& operator=(const EtwTrace&) = delete;
  ~EtwTrace();

  [[nodiscard]] bool IsOpen() const noexcept { return handle_ != kInvalid; }
  [[nodiscard]] std::uint64_t handle() const noexcept { return handle_; }

 private:
  friend struct detail::EtwOwnerAccess;
  explicit EtwTrace(std::uint64_t handle) noexcept;
  void Close() noexcept;

  std::uint64_t handle_ = kInvalid;
};

}  // namespace qi::native
