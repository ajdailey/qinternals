// Native-access lane: the probe report on this build.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>

#include "qi/native/probes.h"

namespace qi::native {
namespace {

// Builds on which every registered interface has been verified available.
constexpr std::array<std::uint32_t, 4> kVerifiedBuilds = {19045, 20348, 26100, 26300};

TEST(ProbesBuildTest, EveryInterfaceIsAvailableOnAVerifiedBuild) {
  const ProbeReport report = RunProbes();
  std::wcout << FormatProbeReport(report);
  const std::uint32_t build = report.build ? report.build->build : 0;
  ASSERT_NE(build, 0U) << "RtlGetVersion is unavailable";
  if (std::ranges::find(kVerifiedBuilds, build) == kVerifiedBuilds.end()) {
    GTEST_SKIP() << "build " << build << " is not in the verified list";
  }
  for (const ProbeResult& result : report.results) {
    EXPECT_EQ(result.status, ProbeStatus::kAvailable)
        << result.interface_name << ": " << result.reason;
  }
}

}  // namespace
}  // namespace qi::native
