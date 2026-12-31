#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "qi/common/expected.h"
#include "qi/native/threads.h"

namespace qi::native {

// This process's modules with their function tables (the PE exception directory), listed before
// a capture: the capture runs with a thread suspended, when listing modules could block on a
// lock that thread holds.
class ModuleMap {
 public:
  // Lists the modules through K32EnumProcessModules and reads each module's headers with
  // ReadProcessMemory, so a module unloaded meanwhile fails the read instead of the process.
  [[nodiscard]] static Result<ModuleMap> OfThisProcess();

  ModuleMap(ModuleMap&& other) noexcept;
  ModuleMap& operator=(ModuleMap&& other) noexcept;
  ModuleMap(const ModuleMap&) = delete;
  ModuleMap& operator=(const ModuleMap&) = delete;
  ~ModuleMap();

  // "<module>+0x<offset>", or "0x<address>" outside every module.
  [[nodiscard]] std::wstring Describe(std::uintptr_t address) const;

 private:
  friend class StackWalker;
  struct State;
  explicit ModuleMap(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

// Captures another thread's stack. Callers hold one through MakeStackCapture and report the
// Result as it is, frames or error.
class StackCapture {
 public:
  static constexpr std::size_t kMaxFrames = 48;

  StackCapture() = default;
  StackCapture(const StackCapture&) = delete;
  StackCapture& operator=(const StackCapture&) = delete;
  StackCapture(StackCapture&&) = delete;
  StackCapture& operator=(StackCapture&&) = delete;
  virtual ~StackCapture() = default;

  // The return addresses of `thread`, innermost first, valid until the next capture. `thread`
  // needs THREAD_SUSPEND_RESUME and THREAD_GET_CONTEXT; the calling thread fails with
  // ERROR_INVALID_PARAMETER.
  [[nodiscard]] virtual Result<std::span<const std::uintptr_t>> Capture(
      ThreadHandle thread, const ModuleMap& modules) = 0;

  // As Capture, for this process's thread `thread_id`.
  [[nodiscard]] virtual Result<std::span<const std::uintptr_t>> CaptureById(
      std::uint32_t thread_id, const ModuleMap& modules) = 0;

  // The exception code that ended the last capture's walk early, whose frames are the ones read
  // before it; nullopt when the walk ended normally or did not run.
  [[nodiscard]] virtual std::optional<std::uint32_t> fault() const noexcept = 0;
};

// Walks the stack into buffers (context and frames) allocated at construction. Between suspending
// the thread and resuming it, Capture calls SuspendThread, GetThreadContext, RtlVirtualUnwind and
// ResumeThread only, and the walk itself allocates nothing and takes no lock, since the suspended
// thread can hold the heap or loader lock. It finds each frame's function in the ModuleMap's
// tables itself; RtlLookupFunctionEntry is not used because it can take loader locks (assumed,
// see src/workers/README.md). An exception during the walk ends it at the frames read so far; its
// dispatch runs on the capturing thread and can take the loader's function-table lock (assumed, not
// measured).
class StackWalker final : public StackCapture {
 public:
  StackWalker();
  StackWalker(const StackWalker&) = delete;
  StackWalker& operator=(const StackWalker&) = delete;
  StackWalker(StackWalker&&) = delete;
  StackWalker& operator=(StackWalker&&) = delete;
  ~StackWalker() override;

  [[nodiscard]] Result<std::span<const std::uintptr_t>> Capture(ThreadHandle thread,
                                                                const ModuleMap& modules) override;
  [[nodiscard]] Result<std::span<const std::uintptr_t>> CaptureById(
      std::uint32_t thread_id, const ModuleMap& modules) override;
  [[nodiscard]] std::optional<std::uint32_t> fault() const noexcept override;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

// Captures nothing: Capture and CaptureById fail with ERROR_NOT_SUPPORTED, operation "stack
// capture unavailable under emulation; use the ARM64 build". It suspends nothing; building the
// error allocates. An x64 build run emulated on ARM64 Windows uses it, since its unwind stops
// after two ntdll frames there (observed on a hosted windows-11-arm runner).
class UnavailableStackCapture final : public StackCapture {
 public:
  [[nodiscard]] Result<std::span<const std::uintptr_t>> Capture(ThreadHandle thread,
                                                                const ModuleMap& modules) override;
  [[nodiscard]] Result<std::span<const std::uintptr_t>> CaptureById(
      std::uint32_t thread_id, const ModuleMap& modules) override;
  [[nodiscard]] std::optional<std::uint32_t> fault() const noexcept override;
};

// The capture for this process: UnavailableStackCapture in an x64 build whose host machine
// (IsWow64Process2) is ARM64, StackWalker otherwise and when the probe fails. The probe runs once
// per process, at the first call of this or StackCaptureProbeFailure.
[[nodiscard]] std::unique_ptr<StackCapture> MakeStackCapture();

// The error of a failed MakeStackCapture probe, for the caller to log; nullopt when it succeeded.
[[nodiscard]] std::optional<Error> StackCaptureProbeFailure();

}  // namespace qi::native
