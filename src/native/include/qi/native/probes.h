#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/native/windows_build.h"

namespace qi::native {

enum class ProbeStatus : std::uint8_t { kAvailable, kUnavailable };

struct ProbeResult {
  std::wstring interface_name;
  ProbeStatus status = ProbeStatus::kUnavailable;
  // Why the interface is unavailable; empty when available.
  std::wstring reason;
};

struct ProbeReport {
  std::optional<WindowsBuild> build;  // nullopt when RtlGetVersion is absent or fails
  std::optional<bool> elevated;       // nullopt when the token query fails
  std::vector<ProbeResult> results;   // One per registered interface, in registration order.
};

// Interface names of the probes a consumer chooses an implementation by.
inline constexpr std::wstring_view kSystemProcessProbe =
    L"NtQuerySystemInformation(SystemProcessInformation) layout";
inline constexpr std::wstring_view kProcessorCountersProbe =
    L"NtQuerySystemInformation(SystemProcessorPerformanceInformation, SystemInterruptInformation) "
    L"layout";
inline constexpr std::wstring_view kSystemPerformanceProbe =
    L"NtQuerySystemInformation(SystemPerformanceInformation) layout";
inline constexpr std::wstring_view kHandleTableProbe =
    L"NtQuerySystemInformation(SystemExtendedHandleInformation)";
inline constexpr std::wstring_view kObjectTypesProbe = L"NtQueryObject(ObjectTypesInformation)";
inline constexpr std::wstring_view kObjectNameProbe = L"NtQueryObject(ObjectNameInformation)";
inline constexpr std::wstring_view kKeyNameProbe = L"NtQueryKey(KeyNameInformation)";
inline constexpr std::wstring_view kImageInformationProbe =
    L"NtQueryVirtualMemory(MemoryImageInformation)";
inline constexpr std::wstring_view kPebLoader64Probe = L"PEB loader layout, 64-bit";
inline constexpr std::wstring_view kPebLoaderWow64Probe = L"PEB loader layout, WOW64";
inline constexpr std::wstring_view kVolumeNameProbe =
    L"NtQueryInformationFile(FileVolumeNameInformation)";

// The result for the interface named `name`; null when the report has none.
[[nodiscard]] const ProbeResult* FindProbe(const ProbeReport& report, std::wstring_view name);
// Why the interface named `name` is unavailable, "not probed" when the report has no result for it;
// nullopt when it is available.
[[nodiscard]] std::optional<std::wstring> UnavailableReason(const ProbeReport& report,
                                                            std::wstring_view name);

// Probes every registered undocumented interface: resolves its ntdll export and calls it on
// this process, HKLM\SOFTWARE or the Windows directory, or checks a layout table row against this
// process. A feature built on an interface the report lists as unavailable reports "unavailable on
// this Windows build". Blocks while it walks the system handle table and loads and frees psapi.dll:
// run it once at startup from a worker.
[[nodiscard]] ProbeReport RunProbes();

// The interface names RunProbes reports, in its order.
[[nodiscard]] std::vector<std::wstring_view> RegisteredInterfaces();

// The report as text: a line with the Windows version, architecture and elevation, then one
// line per interface, "available" or "unavailable on this Windows build: <reason>".
[[nodiscard]] std::wstring FormatProbeReport(const ProbeReport& report);

}  // namespace qi::native
