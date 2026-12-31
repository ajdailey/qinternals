#include "qi/native/threads.h"

#include <wil/resource.h>
#include <windows.h>
// tlhelp32.h needs windows.h first.
#include <tlhelp32.h>
#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>

#include <bit>
#include <cstddef>
#endif

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <system_error>
#include <utility>

#include "nt/ntdll.h"
#include "process_info.h"

namespace qi::native {
namespace {

[[nodiscard]] DWORD TimeoutMilliseconds(std::optional<std::chrono::milliseconds> timeout) noexcept {
  if (!timeout) {
    return INFINITE;
  }
  const auto count = timeout->count();
  if (count <= 0) {
    return 0;
  }
  // INFINITE is the largest DWORD; longer finite waits are cut just below it.
  return std::cmp_greater_equal(count, INFINITE) ? INFINITE - 1 : static_cast<DWORD>(count);
}

[[noreturn]] void ThrowWaitFailed(DWORD error) {
  throw std::system_error(static_cast<int>(error), std::system_category(),
                          "WaitForMultipleObjects");
}

// The description of thread `id`, empty when it has none or the thread cannot be opened.
[[nodiscard]] std::wstring ThreadName(DWORD id) {
  const wil::unique_handle opened(OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id));
  if (!opened) {
    return {};
  }
  wil::unique_hlocal_string description;
  if (FAILED(GetThreadDescription(opened.get(), &description)) || !description) {
    return {};
  }
  return description.get();
}

#if defined(__SANITIZE_ADDRESS__)
constexpr DWORD kSuspendFailed = static_cast<DWORD>(-1);

// A thread's stack reservation: every region of the allocation that holds its stack pointer.
struct StackReservation {
  void* base = nullptr;
  std::size_t size = 0;
};

// The stack reservation of the suspended `thread`, through GetThreadContext and VirtualQuery;
// nullopt when either fails.
[[nodiscard]] std::optional<StackReservation> StackReservationOf(HANDLE thread) noexcept {
  CONTEXT context{};
  context.ContextFlags = CONTEXT_CONTROL;
  if (GetThreadContext(thread, &context) == 0) {
    return std::nullopt;
  }
#if defined(_M_X64)
  const auto stack_pointer = static_cast<std::uintptr_t>(context.Rsp);
#else
  const auto stack_pointer = static_cast<std::uintptr_t>(context.Sp);
#endif
  MEMORY_BASIC_INFORMATION region{};
  if (VirtualQuery(std::bit_cast<const void*>(stack_pointer), &region, sizeof(region)) == 0) {
    return std::nullopt;
  }
  void* const base = region.AllocationBase;
  auto end = std::bit_cast<std::uintptr_t>(base);
  while (VirtualQuery(std::bit_cast<const void*>(end), &region, sizeof(region)) != 0 &&
         region.AllocationBase == base) {
    end = std::bit_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize;
  }
  return StackReservation{.base = base, .size = end - std::bit_cast<std::uintptr_t>(base)};
}
#endif

}  // namespace

Result<void> NameCurrentThread(std::wstring_view name) {
  const std::wstring text(name);
  if (const HRESULT result = SetThreadDescription(GetCurrentThread(), text.c_str());
      FAILED(result)) {
    return std::unexpected(Error::HResult(result, std::format(L"SetThreadDescription({})", name)));
  }
  return {};
}

std::wstring CurrentThreadName() {
  wil::unique_hlocal_string description;
  if (FAILED(GetThreadDescription(GetCurrentThread(), &description)) || !description) {
    return {};
  }
  return description.get();
}

std::uint32_t CurrentThreadId() noexcept { return GetCurrentThreadId(); }

std::uint32_t ThreadIdOf(ThreadHandle thread) noexcept { return GetThreadId(thread); }

Result<bool> TerminateThreadAndWait(ThreadHandle thread, std::chrono::milliseconds bound) {
#if defined(__SANITIZE_ADDRESS__)
  // Read while the thread can no longer move; TerminateThread then never resumes it.
  const bool suspended = SuspendThread(thread) != kSuspendFailed;
  const std::optional<StackReservation> stack =
      suspended ? StackReservationOf(thread) : std::nullopt;
#endif
  // TerminateThread is asynchronous: the thread has ended once its handle is signaled.
  if (TerminateThread(thread, 0) == 0) {
    const DWORD error = GetLastError();
#if defined(__SANITIZE_ADDRESS__)
    if (suspended) {
      ResumeThread(thread);
    }
#endif
    return std::unexpected(Error::Win32(error, L"TerminateThread"));
  }
  const DWORD waited = WaitForSingleObject(thread, static_cast<DWORD>(bound.count()));
  if (waited == WAIT_TIMEOUT) {
    return false;
  }
  if (waited != WAIT_OBJECT_0) {
    return std::unexpected(Error::Win32(GetLastError(), L"WaitForSingleObject(thread)"));
  }
#if defined(__SANITIZE_ADDRESS__)
  if (stack) {
    __asan_unpoison_memory_region(stack->base, stack->size);
  }
#endif
  return true;
}

bool ThreadHasExited(ThreadHandle thread) noexcept {
  return WaitForSingleObject(thread, 0) == WAIT_OBJECT_0;
}

Result<void> RaiseToNormalPriority(ThreadHandle thread) {
  if (SetThreadPriority(thread, THREAD_PRIORITY_NORMAL) == 0) {
    return std::unexpected(Error::Win32(GetLastError(), L"SetThreadPriority(thread)"));
  }
  return {};
}

Result<OwnedThreadHandle> OwnedThreadHandle::Duplicate(ThreadHandle thread) {
  HANDLE duplicate = nullptr;
  if (DuplicateHandle(GetCurrentProcess(), thread, GetCurrentProcess(), &duplicate, 0, FALSE,
                      DUPLICATE_SAME_ACCESS) == 0) {
    return std::unexpected(Error::Win32(GetLastError(), L"DuplicateHandle(thread)"));
  }
  return OwnedThreadHandle(duplicate);
}

OwnedThreadHandle::OwnedThreadHandle(void* handle) noexcept : handle_(handle) {}

OwnedThreadHandle::OwnedThreadHandle(OwnedThreadHandle&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)) {}

OwnedThreadHandle& OwnedThreadHandle::operator=(OwnedThreadHandle&& other) noexcept {
  if (this != &other) {
    if (handle_ != nullptr) {
      CloseHandle(handle_);
    }
    handle_ = std::exchange(other.handle_, nullptr);
  }
  return *this;
}

OwnedThreadHandle::~OwnedThreadHandle() {
  if (handle_ != nullptr) {
    CloseHandle(handle_);
  }
}

bool OwnedThreadHandle::WaitForExitUntil(
    std::chrono::steady_clock::time_point deadline) const noexcept {
  const auto left = std::chrono::ceil<std::chrono::milliseconds>(std::max(
      deadline - std::chrono::steady_clock::now(), std::chrono::steady_clock::duration::zero()));
  return WaitForSingleObject(handle_, TimeoutMilliseconds(left)) == WAIT_OBJECT_0;
}

void TerminateThisProcess(std::uint32_t exit_code) noexcept {
  TerminateProcess(GetCurrentProcess(), exit_code);
  // TerminateProcess on the calling process does not return; ExitProcess covers a failed call.
  ExitProcess(exit_code);
}

void ParkCurrentThread() noexcept {
  for (;;) {
    SleepEx(INFINITE, FALSE);
  }
}

BackgroundModeScope::BackgroundModeScope() noexcept
    : active_(SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN) != 0) {}

BackgroundModeScope::~BackgroundModeScope() {
  if (active_) {
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
  }
}

Result<KernelEvent> KernelEvent::Create() {
  HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (event == nullptr) {
    return std::unexpected(Error::Win32(GetLastError(), L"CreateEventW"));
  }
  return KernelEvent(event);
}

KernelEvent::KernelEvent(void* handle) noexcept : handle_(handle) {}

KernelEvent::KernelEvent(KernelEvent&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)) {}

KernelEvent& KernelEvent::operator=(KernelEvent&& other) noexcept {
  if (this != &other) {
    if (handle_ != nullptr) {
      CloseHandle(handle_);
    }
    handle_ = std::exchange(other.handle_, nullptr);
  }
  return *this;
}

KernelEvent::~KernelEvent() {
  if (handle_ != nullptr) {
    CloseHandle(handle_);
  }
}

void KernelEvent::Set() const noexcept { SetEvent(handle_); }

void KernelEvent::Reset() const noexcept { ResetEvent(handle_); }

bool KernelEvent::WaitFor(std::optional<std::chrono::milliseconds> timeout) const {
  switch (WaitForSingleObject(handle_, TimeoutMilliseconds(timeout))) {
    case WAIT_OBJECT_0:
      return true;
    case WAIT_TIMEOUT:
      return false;
    default:
      ThrowWaitFailed(GetLastError());
  }
}

std::optional<int> KernelEvent::WaitForEither(const KernelEvent& first, const KernelEvent& second,
                                              std::optional<std::chrono::milliseconds> timeout) {
  const std::array<HANDLE, 2> handles = {first.handle_, second.handle_};
  const DWORD result = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(),
                                              FALSE, TimeoutMilliseconds(timeout));
  if (result == WAIT_OBJECT_0) {
    return 0;
  }
  if (result == WAIT_OBJECT_0 + 1) {
    return 1;
  }
  if (result == WAIT_TIMEOUT) {
    return std::nullopt;
  }
  ThrowWaitFailed(GetLastError());
}

Result<std::vector<ThreadEntry>> ListThisProcessThreads() {
  const wil::unique_tool_help_snapshot snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
  if (!snapshot) {
    return std::unexpected(Error::Win32(GetLastError(), L"CreateToolhelp32Snapshot"));
  }
  const DWORD self = GetCurrentProcessId();
  std::vector<ThreadEntry> threads;
  THREADENTRY32 entry{};
  entry.dwSize = sizeof(entry);
  for (BOOL more = Thread32First(snapshot.get(), &entry); more != 0;
       more = Thread32Next(snapshot.get(), &entry)) {
    if (entry.th32OwnerProcessID == self) {
      threads.push_back({.id = entry.th32ThreadID, .name = ThreadName(entry.th32ThreadID)});
    }
    entry.dwSize = sizeof(entry);
  }
  if (const DWORD error = GetLastError(); error != ERROR_NO_MORE_FILES) {
    return std::unexpected(Error::Win32(error, L"Thread32Next"));
  }
  return threads;
}

std::wstring ThreadStartModule(std::uint32_t id) {
  const nt::NtQueryInformationThreadFn query = nt::Ntdll().query_information_thread;
  if (query == nullptr) {
    return {};
  }
  const wil::unique_handle opened(OpenThread(THREAD_QUERY_INFORMATION, FALSE, id));
  if (!opened) {
    return {};
  }
  void* start = nullptr;
  if (query(opened.get(), nt::kThreadQuerySetWin32StartAddress, static_cast<void*>(&start),
            static_cast<ULONG>(sizeof(start)), nullptr) < 0 ||
      start == nullptr) {
    return {};
  }
  wil::unique_hmodule module;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, static_cast<LPCWSTR>(start),
                         module.put()) == FALSE) {
    return {};
  }
  const Result<std::wstring> path = ModuleFileName(module.get());
  return path ? std::wstring(FileNamePart(*path)) : std::wstring();
}

std::wstring ExecutableFileName() {
  const Result<std::wstring> path = ModuleFileName(nullptr);
  return path ? std::wstring(FileNamePart(*path)) : std::wstring();
}

}  // namespace qi::native
