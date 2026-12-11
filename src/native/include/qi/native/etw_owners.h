#pragma once

#include <cstdint>
#include <string>

namespace qi::native {

namespace detail {
struct EtwOwnerAccess;
}  // namespace detail

// Owns an ETW controller session (StartTraceW). The destructor stops it with
// ControlTraceW(EVENT_TRACE_CONTROL_STOP): a real-time session otherwise outlives the process.
// Handle 0 means no session.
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

 private:
  friend struct detail::EtwOwnerAccess;
  EtwSession(std::uint64_t handle, std::wstring name) noexcept;
  void Stop() noexcept;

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
