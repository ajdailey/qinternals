#pragma once

#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "qi/common/expected.h"

namespace qi::native {

// Whether a helper may call win32k, which windows, menus and drawing need.
enum class WindowCalls : std::uint8_t {
  kRefused,
  kAllowed,  // For a program that imports user32.dll, whose load calls win32k.
};

struct HelperStart {
  std::wstring_view arguments;   // Constant text of this program, after its name.
  std::size_t most_memory = 0;   // Bytes of private memory the process may commit.
  std::size_t request_pipe = 0;  // What each pipe should hold, in bytes.
  std::size_t reply_pipe = 0;
  WindowCalls window_calls = WindowCalls::kRefused;
};

// This program's executable started once more as a helper with almost no rights:
//
// - MakeLowToken's token, and mitigation policies set before its first instruction: no child
//   process, no code but the images it loads, images signed by Microsoft only (the executable
//   itself aside) and none from a share or written at low integrity, no extension points, invalid
//   handles end it, and no win32k calls unless WindowCalls::kAllowed.
// - A job of its own, which ends with this object: one process, a memory limit, and a crash that
//   ends it without error reporting. When this process is in no job, also the UI limits: no
//   clipboard, no handle of another program's window. Windows refuses them inside another job.
// - It inherits two pipe ends and nothing else, and the variables KeptEnvironment names. It has no
//   console and no window.
//
// This process is shielded from it first (ShieldThisProcess).
class HelperProcess {
 public:
  [[nodiscard]] static Result<HelperProcess> Start(const HelperStart& start);

  HelperProcess(HelperProcess&& other) noexcept = default;
  HelperProcess& operator=(HelperProcess&& other) noexcept = default;
  HelperProcess(const HelperProcess&) = delete;
  HelperProcess& operator=(const HelperProcess&) = delete;
  // The job's last handle closes, which ends the process.
  ~HelperProcess() = default;

  [[nodiscard]] HANDLE process() const noexcept { return process_.get(); }
  [[nodiscard]] HANDLE job() const noexcept { return job_.get(); }
  // The end this process writes requests to: a write takes what fits and never waits.
  [[nodiscard]] HANDLE requests() const noexcept { return requests_.get(); }
  [[nodiscard]] HANDLE replies() const noexcept { return replies_.get(); }

  // A copy of `handle` in the helper with `access`, by its value there.
  [[nodiscard]] Result<std::uint64_t> Give(HANDLE handle, DWORD access) const;
  // Ends the process. Any thread, while the object lives.
  void Terminate() const noexcept;
  // The most memory the process had committed, in bytes; 0 when it cannot be read.
  [[nodiscard]] std::size_t PeakMemory() const noexcept;

 private:
  HelperProcess() = default;

  wil::unique_handle job_;
  wil::unique_process_handle process_;
  wil::unique_hfile requests_;
  wil::unique_hfile replies_;
};

// Of `block`, an environment block, the variables the system's DLLs need: SystemRoot, SystemDrive
// and windir. All others stay out: one can hold a password, or be read by DbgHelp.
[[nodiscard]] std::wstring KeptEnvironment(const wchar_t* block);

}  // namespace qi::native
