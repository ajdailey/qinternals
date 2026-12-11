#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "qi/common/expected.h"

namespace qi::native {

// Values under HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion; a missing value is empty.
struct WindowsEdition {
  std::wstring product_name;         // ProductName; Windows 11 still writes "Windows 10 ...".
  std::wstring display_version;      // DisplayVersion: "22H2".
  std::wstring installation_type;    // InstallationType: "Client", "Server", "Server Core".
  std::optional<std::uint32_t> ubr;  // UBR, the update build revision.
};

[[nodiscard]] Result<WindowsEdition> QueryWindowsEdition();

enum class Machine : std::uint8_t { kX64, kArm64, kX86, kOther };

// The operating system's architecture (IsWow64Process2's native machine). An x64 process under
// emulation on ARM64 Windows reads kArm64.
[[nodiscard]] Result<Machine> QueryOsMachine();

// Whether Windows' app mode is dark: AppsUseLightTheme 0 under
// HKCU\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize. A missing value reads
// light. Blocks on a registry read: call it from a worker.
[[nodiscard]] Result<bool> QueryAppsUseDarkTheme();

// The local time and its offset from UTC, in minutes east of UTC.
struct LocalTime {
  std::uint16_t year = 0;
  std::uint16_t month = 0;
  std::uint16_t day = 0;
  std::uint16_t hour = 0;
  std::uint16_t minute = 0;
  std::uint16_t second = 0;
  std::uint16_t millisecond = 0;
  std::int32_t offset_minutes = 0;
};

// The current local time (GetSystemTimePreciseAsFileTime, then the current time zone rules).
// All fields are zero when a conversion fails.
[[nodiscard]] LocalTime LocalTimeNow() noexcept;
// LocalTimeNow for `utc`, in FILETIME units (100 ns since 1601).
[[nodiscard]] LocalTime LocalTimeAt(std::uint64_t utc) noexcept;
// A zone with no daylight time: local = UTC - bias_minutes (the TIME_ZONE_INFORMATION sign: -60
// is UTC+1).
struct FixedZone {
  std::int32_t bias_minutes = 0;
};
// LocalTimeAt in `zone`, for tests of the offset arithmetic.
[[nodiscard]] LocalTime LocalTimeAt(std::uint64_t utc, FixedZone zone) noexcept;

// The value of environment variable `name`; ERROR_ENVVAR_NOT_FOUND when it is not set.
[[nodiscard]] Result<std::wstring> EnvironmentVariable(std::wstring_view name);

// The full path of this process's executable, any length.
[[nodiscard]] Result<std::wstring> ExecutablePath();

// The folder holding this process's executable (FolderOf its module path).
[[nodiscard]] Result<std::wstring> ExecutableFolder();

// The folder part of `file_path`: the text before the last separator, without it, except that a
// drive root keeps it ("E:\qi.exe" gives "E:\", since "E:" names that drive's current folder).
// Empty when there is no separator.
[[nodiscard]] std::wstring FolderOf(std::wstring_view file_path);

[[nodiscard]] std::uint32_t CurrentProcessId() noexcept;

// False only when process `id` is known to have exited or never existed; a process this one
// cannot open (access denied) counts as running.
[[nodiscard]] bool ProcessIsRunning(std::uint32_t id) noexcept;

}  // namespace qi::native
