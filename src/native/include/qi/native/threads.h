#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "qi/common/expected.h"

namespace qi::native {

// The thread handle std::jthread::native_handle returns.
using ThreadHandle = std::jthread::native_handle_type;

// Names the calling thread (SetThreadDescription); debuggers, dumps and ListThisProcessThreads
// show the name.
[[nodiscard]] Result<void> NameCurrentThread(std::wstring_view name);

// The calling thread's description (GetThreadDescription); empty when it has none or the call
// fails.
[[nodiscard]] std::wstring CurrentThreadName();

[[nodiscard]] std::uint32_t CurrentThreadId() noexcept;
[[nodiscard]] std::uint32_t ThreadIdOf(ThreadHandle thread) noexcept;

// TerminateThread on `thread`, then a wait of at most `bound` until it has ended; whether it has.
// One inside a kernel call that cannot be interrupted ends when the call does, and runs no more of
// its own code: the memory the call writes to must stay until then. Its heap blocks and any lock it
// holds are never released: end only a thread known to hold no lock and to be outside the
// loader. Under AddressSanitizer it also unpoisons the thread's stack reservation (read with
// GetThreadContext and VirtualQuery before the termination): the skipped thread exit is assumed,
// not measured, to leave that shadow poisoned for the next thread the system gives the range.
[[nodiscard]] Result<bool> TerminateThreadAndWait(ThreadHandle thread,
                                                  std::chrono::milliseconds bound);

// Whether `thread` has exited (its handle is signaled): a join then returns at once.
[[nodiscard]] bool ThreadHasExited(ThreadHandle thread) noexcept;

// SetThreadPriority(THREAD_PRIORITY_NORMAL) on `thread`, which also raises one in background mode
// (BackgroundModeScope); its I/O priority can stay low. `thread` can enter that mode again after.
[[nodiscard]] Result<void> RaiseToNormalPriority(ThreadHandle thread);

// A duplicate of a thread handle (DuplicateHandle), valid after the original closes.
class OwnedThreadHandle {
 public:
  [[nodiscard]] static Result<OwnedThreadHandle> Duplicate(ThreadHandle thread);

  OwnedThreadHandle(OwnedThreadHandle&& other) noexcept;
  OwnedThreadHandle& operator=(OwnedThreadHandle&& other) noexcept;
  OwnedThreadHandle(const OwnedThreadHandle&) = delete;
  OwnedThreadHandle& operator=(const OwnedThreadHandle&) = delete;
  ~OwnedThreadHandle();

  [[nodiscard]] ThreadHandle get() const noexcept { return handle_; }
  // Waits until the thread exits or `deadline` passes; true when it exited. A failed wait counts
  // as not exited.
  [[nodiscard]] bool WaitForExitUntil(
      std::chrono::steady_clock::time_point deadline) const noexcept;

 private:
  explicit OwnedThreadHandle(void* handle) noexcept;

  void* handle_;  // Null after a move.
};

// TerminateProcess on this process: no static destructor, atexit handler or DLL detach runs.
[[noreturn]] void TerminateThisProcess(std::uint32_t exit_code) noexcept;

// Blocks the calling thread until the process ends or TerminateThread ends the thread.
[[noreturn]] void ParkCurrentThread() noexcept;

// Background I/O and memory priority for the calling thread (THREAD_MODE_BACKGROUND_BEGIN) for
// the life of the object, which ends on the thread that created it.
class BackgroundModeScope {
 public:
  BackgroundModeScope() noexcept;
  BackgroundModeScope(const BackgroundModeScope&) = delete;
  BackgroundModeScope& operator=(const BackgroundModeScope&) = delete;
  BackgroundModeScope(BackgroundModeScope&&) = delete;
  BackgroundModeScope& operator=(BackgroundModeScope&&) = delete;
  ~BackgroundModeScope();

  // False when the mode could not be entered; the thread then runs at its normal priority.
  [[nodiscard]] bool active() const noexcept { return active_; }

 private:
  bool active_;
};

// A manual-reset kernel event, initially clear. Set and Reset are one system call each, so a
// thread ended by TerminateThread inside either holds no user-mode lock.
class KernelEvent {
 public:
  [[nodiscard]] static Result<KernelEvent> Create();

  KernelEvent(KernelEvent&& other) noexcept;
  KernelEvent& operator=(KernelEvent&& other) noexcept;
  KernelEvent(const KernelEvent&) = delete;
  KernelEvent& operator=(const KernelEvent&) = delete;
  ~KernelEvent();

  void Set() const noexcept;
  void Reset() const noexcept;

  // Waits until the event is set or `timeout` passes; no timeout waits without bound. True
  // when set. Throws std::system_error when the wait fails (a closed handle).
  [[nodiscard]] bool WaitFor(std::optional<std::chrono::milliseconds> timeout) const;

  // Waits for `first` or `second`, as WaitFor; returns 0 or 1 for the event set (`first` when
  // both are), nullopt on timeout.
  [[nodiscard]] static std::optional<int> WaitForEither(
      const KernelEvent& first, const KernelEvent& second,
      std::optional<std::chrono::milliseconds> timeout);

 private:
  explicit KernelEvent(void* handle) noexcept;

  void* handle_;  // The event HANDLE; null after a move.
};

// A thread of this process and its description (empty when it has none or cannot be read).
struct ThreadEntry {
  std::uint32_t id = 0;
  std::wstring name;
};

// Every thread of this process (CreateToolhelp32Snapshot). A thread that ends while the list is
// read can be missing or listed without a name.
[[nodiscard]] Result<std::vector<ThreadEntry>> ListThisProcessThreads();

// The file name of the module of this process holding thread `id`'s start address
// (NtQueryInformationThread ThreadQuerySetWin32StartAddress); empty when the thread cannot be
// opened, ntdll lacks the export, the query fails or the address is in no module.
[[nodiscard]] std::wstring ThreadStartModule(std::uint32_t id);

// The file name of this process's executable; empty when it cannot be read.
[[nodiscard]] std::wstring ExecutableFileName();

}  // namespace qi::native
