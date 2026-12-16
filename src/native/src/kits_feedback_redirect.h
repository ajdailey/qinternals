#pragma once

#include <windows.h>

#include <array>

#include "qi/common/expected.h"
#include "qi/native/kits_feedback.h"

namespace qi::native {

// The two keys of the setting, below HKEY_LOCAL_MACHINE.
inline constexpr std::array<const wchar_t*, 2> kKitsFeedbackKeys{
    L"SOFTWARE\\Microsoft\\Windows Kits\\Ceip",
    L"SOFTWARE\\Wow6432Node\\Microsoft\\Windows Kits\\Ceip"};

// QueryKitsFeedback below `root` in place of HKEY_LOCAL_MACHINE.
[[nodiscard]] KitsFeedback KitsFeedbackBelow(HKEY root) noexcept;

// While it lives, HKEY_LOCAL_MACHINE in this process names HKLM\HARDWARE, which has no SOFTWARE
// key, so the setting is not there to be read (RegOverridePredefKey). Nothing is written to the
// registry.
//
// Process-wide: an HKLM open on any thread fails or goes to the wrong key meanwhile, and a key
// opened then stays the wrong one. The caller must hold it for one call, with no other thread that
// opens HKLM running.
//
// The destructor restores HKEY_LOCAL_MACHINE. When that fails the process has no usable HKLM: it
// writes the reason to stderr and the debugger output and ends the process with
// kNoLocalMachineExitCode. qinternals.exe normally has no stderr, so its user sees it end only.
class LocalMachineRedirect {
 public:
  static constexpr UINT kNoLocalMachineExitCode = 72;

  // Fails, with nothing changed, when HARDWARE does not open or one of kKitsFeedbackKeys is or may
  // be below it.
  [[nodiscard]] static Result<LocalMachineRedirect> Set();

  LocalMachineRedirect(LocalMachineRedirect&& other) noexcept;
  LocalMachineRedirect& operator=(LocalMachineRedirect&&) = delete;
  LocalMachineRedirect(const LocalMachineRedirect&) = delete;
  LocalMachineRedirect& operator=(const LocalMachineRedirect&) = delete;
  ~LocalMachineRedirect();

 private:
  LocalMachineRedirect() noexcept = default;

  bool set_ = true;  // False after a move.
};

}  // namespace qi::native
