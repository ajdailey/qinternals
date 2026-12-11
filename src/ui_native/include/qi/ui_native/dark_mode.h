#pragma once

#include <windows.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "qi/native/probes.h"
#include "qi/native/windows_build.h"

namespace qi::ui_native {

// The dark-mode interfaces uxtheme.dll exports by ordinal only. One implementation is chosen at
// start (ProbeDarkMode); callers never test which.
class DarkMode {
 public:
  DarkMode() = default;
  DarkMode(const DarkMode&) = delete;
  DarkMode& operator=(const DarkMode&) = delete;
  DarkMode(DarkMode&&) = delete;
  DarkMode& operator=(DarkMode&&) = delete;
  virtual ~DarkMode() = default;

  // AllowDarkModeForWindow (ordinal 133): the scroll bars of `window` follow its dark control
  // theme. Call SetWindowTheme after it.
  virtual void AllowForWindow(HWND window, bool allow) = 0;
  // SetPreferredAppMode (ordinal 135) forced dark or forced light, then FlushMenuThemes
  // (ordinal 136): pop-up menus opened from now on draw that side.
  virtual void SetMenuSide(bool dark) = 0;
};

// The probe report's name for the three ordinals.
inline constexpr std::wstring_view kDarkModeProbe =
    L"uxtheme AllowDarkModeForWindow, SetPreferredAppMode, FlushMenuThemes (ordinals 133, 135, "
    L"136)";

// The first build whose uxtheme exports SetPreferredAppMode at ordinal 135 (Windows 10 1903).
inline constexpr std::uint32_t kAppModeBuild = 18362;

struct DarkModeProbe {
  std::unique_ptr<DarkMode> interfaces;  // Never null.
  native::ProbeResult result;            // kDarkModeProbe, available or the reason.
};

// Loads uxtheme.dll from System32, kept for the process life, and resolves the three ordinals;
// on `build` kAppModeBuild or later with all three present, calls SetPreferredAppMode with the
// default mode once and checks the previous mode it returns. Returns the uxtheme implementation,
// or one whose calls do nothing with the reason: the program then offers Light only. Blocks on
// the module load: call it from a worker, once.
[[nodiscard]] DarkModeProbe ProbeDarkMode(std::optional<native::WindowsBuild> build);

// The Common Controls version loaded in this process (comctl32's DllGetVersion), "6.10.26100"
// for example; empty when comctl32 is not loaded or does not answer.
[[nodiscard]] std::wstring CommonControlsVersion();

}  // namespace qi::ui_native
