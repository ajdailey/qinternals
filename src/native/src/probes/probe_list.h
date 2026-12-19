#pragma once

#include <cstdint>
#include <expected>
#include <string>

namespace qi::native::probes {

// Available, or why the interface is unavailable.
using Outcome = std::expected<void, std::wstring>;

struct Context {
  std::uint32_t build = 0;  // 0 when RtlGetVersion is unavailable
};

// One probe per registered interface; probes.cpp lists them in report order.
[[nodiscard]] Outcome ProbeRtlGetVersion(const Context& context);
[[nodiscard]] Outcome ProbeExtendedHandleInformation(const Context& context);
[[nodiscard]] Outcome ProbeObjectTypesInformation(const Context& context);
[[nodiscard]] Outcome ProbeObjectNameInformation(const Context& context);
[[nodiscard]] Outcome ProbeKeyNameInformation(const Context& context);
[[nodiscard]] Outcome ProbeVolumeNameInformation(const Context& context);
[[nodiscard]] Outcome ProbeProcessCommandLine(const Context& context);
[[nodiscard]] Outcome ProbeSecureProcessFlag(const Context& context);
[[nodiscard]] Outcome ProbeMappedFileName(const Context& context);
[[nodiscard]] Outcome ProbeImageInformation(const Context& context);
[[nodiscard]] Outcome ProbeThreadStartAddress(const Context& context);
[[nodiscard]] Outcome ProbePebLoader64(const Context& context);
[[nodiscard]] Outcome ProbePebLoaderWow64(const Context& context);
[[nodiscard]] Outcome ProbeProcessParameters64(const Context& context);
[[nodiscard]] Outcome ProbeProcessParametersWow64(const Context& context);
[[nodiscard]] Outcome ProbeSystemProcessLayout(const Context& context);
[[nodiscard]] Outcome ProbeProcessorCounters(const Context& context);
[[nodiscard]] Outcome ProbeSystemPerformance(const Context& context);

}  // namespace qi::native::probes
