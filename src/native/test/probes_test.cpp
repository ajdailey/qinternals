#include "qi/native/probes.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/version.h"

namespace qi::native {
namespace {

constexpr std::uint32_t kMockBuild = 26300;
constexpr std::uint32_t kWindowsMajor = 10;

TEST(ProbesTest, ReportListsEveryRegisteredInterfaceOnce) {
  const std::vector<std::wstring_view> registered = RegisteredInterfaces();
  ASSERT_FALSE(registered.empty());
  EXPECT_EQ(std::set<std::wstring_view>(registered.begin(), registered.end()).size(),
            registered.size());

  const ProbeReport report = RunProbes();
  ASSERT_EQ(report.results.size(), registered.size());
  for (std::size_t i = 0; i < registered.size(); ++i) {
    const ProbeResult& result = report.results.at(i);
    EXPECT_EQ(result.interface_name, registered.at(i));
    // An unavailable interface says why; an available one carries no reason.
    EXPECT_EQ(result.status == ProbeStatus::kUnavailable, !result.reason.empty())
        << result.interface_name;
  }
}

TEST(ProbesTest, FormatsOneLinePerInterface) {
  const ProbeReport report{
      .build = WindowsBuild{.major = kWindowsMajor, .minor = 0, .build = kMockBuild},
      .elevated = false,
      .results = {ProbeResult{.interface_name = L"MockAvailable",
                              .status = ProbeStatus::kAvailable,
                              .reason = L""},
                  ProbeResult{.interface_name = L"MockMissing",
                              .status = ProbeStatus::kUnavailable,
                              .reason = L"ntdll does not export MockMissing"}},
  };
  EXPECT_EQ(FormatProbeReport(report),
            std::wstring(L"Windows 10.0.26300 ") + std::wstring(kArchitecture) +
                L", not elevated\n"
                L"MockAvailable: available\n"
                L"MockMissing: unavailable on this Windows build: ntdll does not export "
                L"MockMissing\n");
}

}  // namespace
}  // namespace qi::native
