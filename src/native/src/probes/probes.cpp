#include "qi/native/probes.h"

#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "probes/probe_list.h"
#include "qi/common/version.h"
#include "qi/native/elevation.h"

namespace qi::native {
namespace {

struct ProbeDefinition {
  std::wstring_view interface_name;
  probes::Outcome (*run)(const probes::Context&);
};

// Every undocumented interface the native-access library uses, in report order.
constexpr std::array kProbes = {
    ProbeDefinition{.interface_name = L"RtlGetVersion", .run = probes::ProbeRtlGetVersion},
    ProbeDefinition{.interface_name = kHandleTableProbe,
                    .run = probes::ProbeExtendedHandleInformation},
    ProbeDefinition{.interface_name = kObjectTypesProbe,
                    .run = probes::ProbeObjectTypesInformation},
    ProbeDefinition{.interface_name = kObjectNameProbe, .run = probes::ProbeObjectNameInformation},
    ProbeDefinition{.interface_name = kKeyNameProbe, .run = probes::ProbeKeyNameInformation},
    ProbeDefinition{.interface_name = kVolumeNameProbe, .run = probes::ProbeVolumeNameInformation},
    ProbeDefinition{.interface_name = L"NtQueryInformationProcess(ProcessCommandLineInformation)",
                    .run = probes::ProbeProcessCommandLine},
    ProbeDefinition{
        .interface_name = L"NtQueryInformationProcess(ProcessBasicInformation, extended)",
        .run = probes::ProbeSecureProcessFlag},
    ProbeDefinition{.interface_name = L"NtQueryVirtualMemory(MemoryMappedFilenameInformation)",
                    .run = probes::ProbeMappedFileName},
    ProbeDefinition{.interface_name = kImageInformationProbe, .run = probes::ProbeImageInformation},
    ProbeDefinition{.interface_name = L"NtQueryInformationThread(ThreadQuerySetWin32StartAddress)",
                    .run = probes::ProbeThreadStartAddress},
    ProbeDefinition{.interface_name = kPebLoader64Probe, .run = probes::ProbePebLoader64},
    ProbeDefinition{.interface_name = kPebLoaderWow64Probe, .run = probes::ProbePebLoaderWow64},
    ProbeDefinition{.interface_name = L"RTL_USER_PROCESS_PARAMETERS layout, 64-bit",
                    .run = probes::ProbeProcessParameters64},
    ProbeDefinition{.interface_name = L"RTL_USER_PROCESS_PARAMETERS layout, WOW64",
                    .run = probes::ProbeProcessParametersWow64},
    ProbeDefinition{.interface_name = kSystemProcessProbe, .run = probes::ProbeSystemProcessLayout},
    ProbeDefinition{.interface_name = kProcessorCountersProbe,
                    .run = probes::ProbeProcessorCounters},
    ProbeDefinition{.interface_name = kSystemPerformanceProbe,
                    .run = probes::ProbeSystemPerformance},
};

}  // namespace

ProbeReport RunProbes() {
  ProbeReport report;
  if (const Result<WindowsBuild> build = QueryWindowsBuild()) {
    report.build = *build;
  }
  if (const Result<Elevation> elevation = QueryElevation()) {
    report.elevated = elevation->elevated;
  }
  const probes::Context context{.build = report.build ? report.build->build : 0};
  report.results.reserve(kProbes.size());
  for (const ProbeDefinition& probe : kProbes) {
    const probes::Outcome outcome = probe.run(context);
    report.results.push_back(ProbeResult{
        .interface_name = std::wstring(probe.interface_name),
        .status = outcome ? ProbeStatus::kAvailable : ProbeStatus::kUnavailable,
        .reason = outcome ? std::wstring() : outcome.error(),
    });
  }
  return report;
}

const ProbeResult* FindProbe(const ProbeReport& report, std::wstring_view name) {
  for (const ProbeResult& result : report.results) {
    if (result.interface_name == name) {
      return &result;
    }
  }
  return nullptr;
}

std::optional<std::wstring> UnavailableReason(const ProbeReport& report, std::wstring_view name) {
  const ProbeResult* result = FindProbe(report, name);
  if (result == nullptr) {
    return std::wstring(L"not probed");
  }
  if (result->status != ProbeStatus::kAvailable) {
    return result->reason;
  }
  return std::nullopt;
}

std::vector<std::wstring_view> RegisteredInterfaces() {
  std::vector<std::wstring_view> names;
  names.reserve(kProbes.size());
  for (const ProbeDefinition& probe : kProbes) {
    names.push_back(probe.interface_name);
  }
  return names;
}

std::wstring FormatProbeReport(const ProbeReport& report) {
  const std::wstring version = report.build ? std::format(L"Windows {}.{}.{}", report.build->major,
                                                          report.build->minor, report.build->build)
                                            : std::wstring(L"Windows version unknown");
  const std::wstring_view elevation =
      !report.elevated ? L"elevation unknown" : (*report.elevated ? L"elevated" : L"not elevated");
  std::wstring text = std::format(L"{} {}, {}\n", version, kArchitecture, elevation);
  for (const ProbeResult& result : report.results) {
    if (result.status == ProbeStatus::kAvailable) {
      text += std::format(L"{}: available\n", result.interface_name);
    } else {
      text += std::format(L"{}: unavailable on this Windows build: {}\n", result.interface_name,
                          result.reason);
    }
  }
  return text;
}

}  // namespace qi::native
