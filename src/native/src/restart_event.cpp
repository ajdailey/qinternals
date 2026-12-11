#include "qi/native/restart_event.h"

#include <wil/resource.h>
#include <windows.h>
// sddl.h needs windows.h first.
#include <sddl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <random>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

namespace qi::native {
namespace {

constexpr std::wstring_view kPrefix = LR"(Local\QInternals.Restart.)";
constexpr std::size_t kNameLength = 32;
// Protected from inheritance; Administrators may set the event (EVENT_MODIFY_STATE, 0x2). The
// creator's handle keeps the access it was created with.
constexpr const wchar_t* kSecurity = L"D:P(A;;0x2;;;BA)";

[[nodiscard]] std::wstring RandomName() {
  // The system's generator (rand_s), whose values no other process can predict.
  std::random_device random;
  std::wstring name;
  while (name.size() < kNameLength) {
    name.append(std::format(L"{:08x}", random()));
  }
  return name;
}

[[nodiscard]] bool IsName(std::wstring_view name) noexcept {
  return name.size() == kNameLength &&
         name.find_first_not_of(L"0123456789abcdef") == std::wstring_view::npos;
}

}  // namespace

Result<RestartEvent> RestartEvent::Create() {
  wil::unique_hlocal_security_descriptor descriptor;
  if (ConvertStringSecurityDescriptorToSecurityDescriptorW(kSecurity, SDDL_REVISION_1,
                                                           descriptor.put(), nullptr) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"restart event security descriptor"));
  }
  SECURITY_ATTRIBUTES security{.nLength = sizeof(SECURITY_ATTRIBUTES),
                               .lpSecurityDescriptor = descriptor.get(),
                               .bInheritHandle = FALSE};
  std::wstring name = RandomName();
  const std::wstring full = std::wstring(kPrefix) + name;
  HANDLE const handle = CreateEventExW(&security, full.c_str(), CREATE_EVENT_MANUAL_RESET,
                                       SYNCHRONIZE | EVENT_MODIFY_STATE);
  const DWORD error = GetLastError();
  if (handle == nullptr) {
    return std::unexpected(Error::Win32(error, L"CreateEventExW(restart event)"));
  }
  RestartEvent event(handle, std::move(name));
  if (error == ERROR_ALREADY_EXISTS) {
    return std::unexpected(Error::Win32(error, L"CreateEventExW(restart event)"));
  }
  return event;
}

RestartEvent::RestartEvent(void* handle, std::wstring name) noexcept
    : handle_(handle), name_(std::move(name)) {}

RestartEvent::RestartEvent(RestartEvent&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)), name_(std::move(other.name_)) {}

RestartEvent& RestartEvent::operator=(RestartEvent&& other) noexcept {
  std::swap(handle_, other.handle_);
  std::swap(name_, other.name_);
  return *this;
}

RestartEvent::~RestartEvent() {
  if (handle_ != nullptr) {
    static_cast<void>(CloseHandle(handle_));
  }
}

RestartOutcome RestartEvent::Wait(void* process, std::chrono::milliseconds bound,
                                  const std::stop_token& stop) const {
  const std::array<HANDLE, 2> handles{handle_, process};
  DWORD count = process != nullptr ? 2 : 1;
  const auto deadline = std::chrono::steady_clock::now() + bound;
  for (;;) {
    if (stop.stop_requested()) {
      return RestartOutcome::kStopped;
    }
    // The event first: an instance that set it and ended at once did start.
    const DWORD ended = WaitForMultipleObjects(count, handles.data(), FALSE,
                                               static_cast<DWORD>(kRestartPoll.count()));
    if (ended == WAIT_OBJECT_0) {
      return RestartOutcome::kStarted;
    }
    if (ended == WAIT_OBJECT_0 + 1) {
      return RestartOutcome::kExited;
    }
    if (ended == WAIT_FAILED && count == 2) {
      count = 1;  // A process handle that cannot be waited on: the event alone decides.
      continue;
    }
    if (ended == WAIT_FAILED || std::chrono::steady_clock::now() >= deadline) {
      return RestartOutcome::kTimedOut;
    }
  }
}

Result<void> SignalRestart(std::wstring_view name) {
  if (!IsName(name)) {
    return std::unexpected(Error::Win32(ERROR_INVALID_NAME, L"restart event name"));
  }
  const std::wstring full = std::wstring(kPrefix).append(name);
  const wil::unique_handle event(OpenEventW(EVENT_MODIFY_STATE, FALSE, full.c_str()));
  if (!event) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"OpenEventW(restart event)"));
  }
  if (SetEvent(event.get()) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"SetEvent(restart event)"));
  }
  return {};
}

}  // namespace qi::native
