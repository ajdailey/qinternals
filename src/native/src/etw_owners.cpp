#include "qi/native/etw_owners.h"

#include <windows.h>
// evntrace.h needs windows.h first.
#include <evntrace.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace qi::native {
namespace {

// The owners hold ETW handles as std::uint64_t. INVALID_PROCESSTRACE_HANDLE casts
// INVALID_HANDLE_VALUE, so it is not a constant expression; owners_test checks kInvalid against it.
static_assert(sizeof(PROCESSTRACE_HANDLE) == sizeof(std::uint64_t));
static_assert(sizeof(CONTROLTRACE_ID) == sizeof(std::uint64_t));

// The longest session or log file name ControlTraceW writes back, in characters.
constexpr std::size_t kNameChars = 1024;

// EVENT_TRACE_PROPERTIES with room for the session and log file names ControlTraceW returns.
struct StopProperties {
  EVENT_TRACE_PROPERTIES properties;
  std::array<wchar_t, kNameChars> session_name;
  std::array<wchar_t, kNameChars> log_file_name;
};

}  // namespace

EtwSession::EtwSession(std::uint64_t handle, std::wstring name) noexcept
    : handle_(handle), name_(std::move(name)) {}

EtwSession::EtwSession(EtwSession&& other) noexcept
    : handle_(std::exchange(other.handle_, 0)), name_(std::move(other.name_)) {}

EtwSession& EtwSession::operator=(EtwSession&& other) noexcept {
  if (this != &other) {
    Stop();
    handle_ = std::exchange(other.handle_, 0);
    name_ = std::move(other.name_);
  }
  return *this;
}

EtwSession::~EtwSession() { Stop(); }

void EtwSession::Stop() noexcept {
  if (handle_ == 0) {
    return;
  }
  StopProperties stop{};
  stop.properties.Wnode.BufferSize = sizeof(stop);
  stop.properties.LoggerNameOffset = offsetof(StopProperties, session_name);
  stop.properties.LogFileNameOffset = offsetof(StopProperties, log_file_name);
  // Nothing to report from a destructor; a session that fails to stop runs until stopped by name.
  static_cast<void>(ControlTraceW(handle_, nullptr, &stop.properties, EVENT_TRACE_CONTROL_STOP));
  handle_ = 0;
}

EtwTrace::EtwTrace(std::uint64_t handle) noexcept : handle_(handle) {}

EtwTrace::EtwTrace(EtwTrace&& other) noexcept : handle_(std::exchange(other.handle_, kInvalid)) {}

EtwTrace& EtwTrace::operator=(EtwTrace&& other) noexcept {
  if (this != &other) {
    Close();
    handle_ = std::exchange(other.handle_, kInvalid);
  }
  return *this;
}

EtwTrace::~EtwTrace() { Close(); }

void EtwTrace::Close() noexcept {
  if (handle_ == kInvalid) {
    return;
  }
  // ERROR_CTX_CLOSE_PENDING means ProcessTrace is still delivering buffered events; the handle
  // is released when it returns.
  static_cast<void>(CloseTrace(handle_));
  handle_ = kInvalid;
}

}  // namespace qi::native
