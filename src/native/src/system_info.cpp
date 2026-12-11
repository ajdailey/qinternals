#include "qi/native/system_info.h"

#include <wil/resource.h>
#include <windows.h>

#include <expected>
#include <format>
#include <string>

namespace qi::native {
namespace {

constexpr const wchar_t* kCurrentVersionKey = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
constexpr DWORD kFirstPathSize = 260;
constexpr DWORD kLongestPath = 32768;
constexpr std::int64_t kTicksPerMinute = 600'000'000;  // FILETIME units: 100 ns.
constexpr unsigned kFileTimeHighShift = 32;

// REG_SZ value `name` under kCurrentVersionKey; empty when it is missing.
[[nodiscard]] Result<std::wstring> ReadString(const wchar_t* name) {
  DWORD size = 0;
  LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE, kCurrentVersionKey, name, RRF_RT_REG_SZ,
                                nullptr, nullptr, &size);
  if (status == ERROR_FILE_NOT_FOUND) {
    return std::wstring();
  }
  if (status != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(static_cast<std::uint32_t>(status), std::format(L"RegGetValueW({})", name)));
  }
  std::wstring value(size / sizeof(wchar_t), L'\0');
  status = RegGetValueW(HKEY_LOCAL_MACHINE, kCurrentVersionKey, name, RRF_RT_REG_SZ, nullptr,
                        value.data(), &size);
  if (status != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(static_cast<std::uint32_t>(status), std::format(L"RegGetValueW({})", name)));
  }
  value.resize(size / sizeof(wchar_t));
  while (!value.empty() && value.back() == L'\0') {
    value.pop_back();
  }
  return value;
}

[[nodiscard]] std::int64_t Ticks(const FILETIME& time) noexcept {
  return static_cast<std::int64_t>((std::uint64_t{time.dwHighDateTime} << kFileTimeHighShift) |
                                   time.dwLowDateTime);
}

}  // namespace

Result<WindowsEdition> QueryWindowsEdition() {
  WindowsEdition edition;
  for (auto [name, field] : {std::pair{L"ProductName", &edition.product_name},
                             std::pair{L"DisplayVersion", &edition.display_version},
                             std::pair{L"InstallationType", &edition.installation_type}}) {
    Result<std::wstring> value = ReadString(name);
    if (!value) {
      return std::unexpected(value.error());
    }
    *field = *std::move(value);
  }
  DWORD ubr = 0;
  DWORD size = sizeof(ubr);
  const LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE, kCurrentVersionKey, L"UBR",
                                      RRF_RT_REG_DWORD, nullptr, &ubr, &size);
  if (status == ERROR_SUCCESS) {
    edition.ubr = ubr;
  } else if (status != ERROR_FILE_NOT_FOUND) {
    return std::unexpected(Error::Win32(static_cast<std::uint32_t>(status), L"RegGetValueW(UBR)"));
  }
  return edition;
}

Result<bool> QueryAppsUseDarkTheme() {
  DWORD light = 1;
  DWORD size = sizeof(light);
  const LSTATUS status = RegGetValueW(
      HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
      L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
  if (status == ERROR_FILE_NOT_FOUND) {
    return false;
  }
  if (status != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(static_cast<std::uint32_t>(status), L"RegGetValueW(AppsUseLightTheme)"));
  }
  return light == 0;
}

Result<Machine> QueryOsMachine() {
  USHORT process = 0;
  USHORT native = 0;
  if (IsWow64Process2(GetCurrentProcess(), &process, &native) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"IsWow64Process2"));
  }
  switch (native) {
    case IMAGE_FILE_MACHINE_AMD64:
      return Machine::kX64;
    case IMAGE_FILE_MACHINE_ARM64:
      return Machine::kArm64;
    case IMAGE_FILE_MACHINE_I386:
      return Machine::kX86;
    default:
      return Machine::kOther;
  }
}

namespace {

// `utc` in `zone`, or in the current zone when `zone` is null.
LocalTime LocalTimeIn(std::uint64_t utc, const TIME_ZONE_INFORMATION* zone) noexcept {
  const FILETIME at{.dwLowDateTime = static_cast<DWORD>(utc),
                    .dwHighDateTime = static_cast<DWORD>(utc >> kFileTimeHighShift)};
  SYSTEMTIME utc_time{};
  SYSTEMTIME local{};
  FILETIME utc_file{};
  FILETIME local_file{};
  // Both sides come from SYSTEMTIME, truncated to the millisecond alike, so the offset is whole
  // minutes.
  if (FileTimeToSystemTime(&at, &utc_time) == 0 ||
      SystemTimeToTzSpecificLocalTime(zone, &utc_time, &local) == 0 ||
      SystemTimeToFileTime(&utc_time, &utc_file) == 0 ||
      SystemTimeToFileTime(&local, &local_file) == 0) {
    return {};
  }
  return LocalTime{
      .year = local.wYear,
      .month = local.wMonth,
      .day = local.wDay,
      .hour = local.wHour,
      .minute = local.wMinute,
      .second = local.wSecond,
      .millisecond = local.wMilliseconds,
      .offset_minutes =
          static_cast<std::int32_t>((Ticks(local_file) - Ticks(utc_file)) / kTicksPerMinute),
  };
}

}  // namespace

LocalTime LocalTimeNow() noexcept {
  FILETIME now{};
  GetSystemTimePreciseAsFileTime(&now);
  return LocalTimeAt((std::uint64_t{now.dwHighDateTime} << kFileTimeHighShift) | now.dwLowDateTime);
}

LocalTime LocalTimeAt(std::uint64_t utc) noexcept { return LocalTimeIn(utc, nullptr); }

LocalTime LocalTimeAt(std::uint64_t utc, FixedZone zone) noexcept {
  TIME_ZONE_INFORMATION information{};
  information.Bias = zone.bias_minutes;
  return LocalTimeIn(utc, &information);
}

Result<std::wstring> EnvironmentVariable(std::wstring_view name) {
  const std::wstring key(name);
  std::wstring value(kFirstPathSize, L'\0');
  for (;;) {
    SetLastError(ERROR_SUCCESS);
    const DWORD length =
        GetEnvironmentVariableW(key.c_str(), value.data(), static_cast<DWORD>(value.size()));
    if (length == 0) {
      const DWORD error = GetLastError();
      if (error != ERROR_SUCCESS) {
        return std::unexpected(
            Error::Win32(error, std::format(L"GetEnvironmentVariableW({})", key)));
      }
      return std::wstring();  // Set and empty.
    }
    if (length < value.size()) {
      value.resize(length);
      return value;
    }
    value.resize(length);  // The size needed, terminator included.
  }
}

Result<std::wstring> ExecutablePath() {
  std::wstring path(kFirstPathSize, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0) {
      const DWORD error = GetLastError();
      return std::unexpected(Error::Win32(error, L"GetModuleFileNameW"));
    }
    if (length < path.size()) {
      path.resize(length);
      return path;
    }
    if (path.size() >= kLongestPath) {
      return std::unexpected(Error::Win32(ERROR_INSUFFICIENT_BUFFER, L"GetModuleFileNameW"));
    }
    path.resize(path.size() * 2);
  }
}

Result<std::wstring> ExecutableFolder() {
  const Result<std::wstring> path = ExecutablePath();
  if (!path) {
    return std::unexpected(path.error());
  }
  std::wstring folder = FolderOf(*path);
  if (folder.empty()) {
    return std::unexpected(Error::Win32(ERROR_BAD_PATHNAME, std::format(L"module path {}", *path)));
  }
  return folder;
}

std::wstring FolderOf(std::wstring_view file_path) {
  const std::size_t separator = file_path.find_last_of(L"\\/");
  if (separator == std::wstring_view::npos) {
    return {};
  }
  std::wstring folder(file_path.substr(0, separator));
  // "E:", "\\?\E:" or "\\?\Volume{guid}": a volume, whose root needs the separator.
  constexpr std::wstring_view kVolumePrefix = L"\\\\?\\Volume{";
  const bool volume = folder.starts_with(kVolumePrefix) && folder.back() == L'}' &&
                      folder.find(L'\\', kVolumePrefix.size()) == std::wstring::npos;
  if (!folder.empty() && (folder.back() == L':' || volume)) {
    folder.push_back(L'\\');
  }
  return folder;
}

std::uint32_t CurrentProcessId() noexcept { return GetCurrentProcessId(); }

bool ProcessIsRunning(std::uint32_t id) noexcept {
  const wil::unique_handle process(OpenProcess(SYNCHRONIZE, FALSE, id));
  if (!process) {
    // ERROR_INVALID_PARAMETER: no process has the id.
    return GetLastError() != ERROR_INVALID_PARAMETER;
  }
  return WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT;
}

}  // namespace qi::native
