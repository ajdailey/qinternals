#include "qi/ui_native/dark_mode.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <shlwapi.h>
#include <wil/resource.h>

#include <bit>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace qi::ui_native {
namespace {

constexpr WORD kAllowDarkModeForWindow = 133;
constexpr WORD kSetPreferredAppMode = 135;
constexpr WORD kFlushMenuThemes = 136;

// SetPreferredAppMode's argument (undocumented): Default, AllowDark, ForceDark, ForceLight, Max.
constexpr int kAppModeDefault = 0;
constexpr int kAppModeForceDark = 2;
constexpr int kAppModeForceLight = 3;
constexpr int kAppModeMax = 4;

using AllowFunction = BOOL(WINAPI*)(HWND, BOOL);
using AppModeFunction = int(WINAPI*)(int);
using FlushFunction = void(WINAPI*)();

// An export by ordinal: GetProcAddress takes the ordinal in the name pointer's low word.
template <typename Function>
[[nodiscard]] Function Ordinal(HMODULE module, WORD ordinal) {
  const FARPROC address =
      GetProcAddress(module, std::bit_cast<LPCSTR>(static_cast<std::uintptr_t>(ordinal)));
  return address == nullptr ? nullptr
                            : reinterpret_cast<Function>(reinterpret_cast<void (*)()>(address));
}

class UxthemeDarkMode final : public DarkMode {
 public:
  UxthemeDarkMode(wil::unique_hmodule module, AllowFunction allow, AppModeFunction app_mode,
                  FlushFunction flush) noexcept
      : module_(std::move(module)), allow_(allow), app_mode_(app_mode), flush_(flush) {}

  void AllowForWindow(HWND window, bool allow) override {
    static_cast<void>(allow_(window, allow ? TRUE : FALSE));
  }
  void SetMenuSide(bool dark) override {
    static_cast<void>(app_mode_(dark ? kAppModeForceDark : kAppModeForceLight));
    flush_();
  }

 private:
  wil::unique_hmodule module_;
  AllowFunction allow_;
  AppModeFunction app_mode_;
  FlushFunction flush_;
};

// Without the ordinals: scroll bars and pop-up menus keep the light side.
class UnavailableDarkMode final : public DarkMode {
 public:
  void AllowForWindow(HWND /*window*/, bool /*allow*/) override {}
  void SetMenuSide(bool /*dark*/) override {}
};

[[nodiscard]] DarkModeProbe Unavailable(std::wstring reason) {
  return {.interfaces = std::make_unique<UnavailableDarkMode>(),
          .result = {.interface_name = std::wstring(kDarkModeProbe),
                     .status = native::ProbeStatus::kUnavailable,
                     .reason = std::move(reason)}};
}

}  // namespace

DarkModeProbe ProbeDarkMode(std::optional<native::WindowsBuild> build) {
  if (!build) {
    return Unavailable(L"the Windows build is unknown");
  }
  if (build->build < kAppModeBuild) {
    return Unavailable(std::format(L"build {} is before {}", build->build, kAppModeBuild));
  }
  wil::unique_hmodule module(LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
  if (!module) {
    return Unavailable(std::format(L"LoadLibraryExW(uxtheme.dll): Win32 error {}", GetLastError()));
  }
  const auto allow = Ordinal<AllowFunction>(module.get(), kAllowDarkModeForWindow);
  const auto app_mode = Ordinal<AppModeFunction>(module.get(), kSetPreferredAppMode);
  const auto flush = Ordinal<FlushFunction>(module.get(), kFlushMenuThemes);
  if (allow == nullptr || app_mode == nullptr || flush == nullptr) {
    return Unavailable(L"uxtheme.dll does not export ordinal 133, 135 or 136");
  }
  const int previous = app_mode(kAppModeDefault);
  if (previous < kAppModeDefault || previous >= kAppModeMax) {
    return Unavailable(std::format(L"SetPreferredAppMode returned {}", previous));
  }
  return {
      .interfaces = std::make_unique<UxthemeDarkMode>(std::move(module), allow, app_mode, flush),
      .result = {.interface_name = std::wstring(kDarkModeProbe),
                 .status = native::ProbeStatus::kAvailable,
                 .reason = {}}};
}

std::wstring CommonControlsVersion() {
  const HMODULE module = GetModuleHandleW(L"comctl32.dll");
  if (module == nullptr) {
    return {};
  }
  const FARPROC address = GetProcAddress(module, "DllGetVersion");
  if (address == nullptr) {
    return {};
  }
  const auto get_version =
      reinterpret_cast<DLLGETVERSIONPROC>(reinterpret_cast<void (*)()>(address));
  DLLVERSIONINFO info{};
  info.cbSize = sizeof(DLLVERSIONINFO);
  if (FAILED(get_version(&info))) {
    return {};
  }
  return std::format(L"{}.{}.{}", info.dwMajorVersion, info.dwMinorVersion, info.dwBuildNumber);
}

}  // namespace qi::ui_native
