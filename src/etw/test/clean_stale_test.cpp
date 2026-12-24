// CleanStale over a fake session list: a session of an owner that is gone is stopped; a running
// owner's, QInternals-Boot, other programs' and malformed names stay; failures are reported.

#include "qi/etw/clean_stale.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <expected>
#include <set>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"

namespace qi::etw {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr ProcessKey kRunning{.pid = 100, .create_time = 7000};

// What a FakeControl answers, and the stops it was asked for.
struct Script {
  std::vector<std::wstring> names{};
  bool list_fails = false;
  std::set<std::wstring> refused{};
  std::vector<std::wstring> stops{};
};

class FakeControl final : public SessionControl {
 public:
  explicit FakeControl(Script& script) : script_(&script) {}

  Result<std::vector<std::wstring>> List() override {
    if (script_->list_fails) {
      return std::unexpected(Error::Win32(kErrorAccessDenied, L"QueryAllTracesW"));
    }
    return script_->names;
  }
  Result<void> Stop(const std::wstring& name) override {
    script_->stops.push_back(name);
    if (script_->refused.contains(name)) {
      return std::unexpected(Error::Win32(kErrorAccessDenied, L"ControlTraceW(stop)"));
    }
    return {};
  }
  bool Exists(const ProcessKey& owner) override { return owner == kRunning; }

 private:
  Script* script_;
};

TEST(CleanStaleTest, OnlySessionsOfAnOwnerThatIsGoneAreStopped) {
  Script script{
      .names = {
          L"QInternals-network-100-7000",  // The running owner: kept.
          L"QInternals-network-100-6999",  // Its PID, another create time: the PID was reused.
          L"QInternals-capture-200-7000",  // No such process.
          L"QInternals-disk-200-7000",
          L"QInternals-Boot",
          L"QInternals-Test-200-0",
          L"NT Kernel Logger",
          L"Other-network-200-7000",
      }};
  FakeControl control(script);
  const StaleSessions cleaned = CleanStale(control);
  const std::vector<std::wstring> expected{
      L"QInternals-network-100-6999", L"QInternals-capture-200-7000", L"QInternals-disk-200-7000"};
  EXPECT_EQ(script.stops, expected);
  EXPECT_EQ(cleaned.stopped, expected);
  EXPECT_TRUE(cleaned.failures.empty());
}

// The system-logger sessions (kernel, rundown) carry the same names: a dead owner's are stopped, a
// running second instance's kept, and QInternals-Boot and the kernel's own logger never match.
TEST(CleanStaleTest, SystemLoggerSessionsFollowTheSameRule) {
  Script script{.names = {
                    L"QInternals-kernel-100-7000",   // A running second instance: kept.
                    L"QInternals-rundown-100-7000",  // Kept.
                    L"QInternals-kernel-300-7000",   // A dead owner: stopped.
                    L"QInternals-rundown-300-7000",  // Stopped.
                    L"QInternals-Boot",
                    L"NT Kernel Logger",
                    L"Circular Kernel Context Logger",
                }};
  FakeControl control(script);
  const StaleSessions cleaned = CleanStale(control);
  const std::vector<std::wstring> expected{L"QInternals-kernel-300-7000",
                                           L"QInternals-rundown-300-7000"};
  EXPECT_EQ(script.stops, expected);
  EXPECT_EQ(cleaned.stopped, expected);
}

TEST(CleanStaleTest, AFailedStopIsReportedAndTheRestGoOn) {
  Script script{.names = {L"QInternals-network-200-1", L"QInternals-network-300-1"},
                .refused = {L"QInternals-network-200-1"}};
  FakeControl control(script);
  const StaleSessions cleaned = CleanStale(control);
  EXPECT_EQ(cleaned.stopped, std::vector<std::wstring>{L"QInternals-network-300-1"});
  ASSERT_EQ(cleaned.failures.size(), 1U);
  EXPECT_EQ(cleaned.failures.at(0).code(), kErrorAccessDenied);
}

TEST(CleanStaleTest, AFailedListIsReported) {
  Script script{.names = {L"QInternals-network-200-1"}, .list_fails = true};
  FakeControl control(script);
  const StaleSessions cleaned = CleanStale(control);
  EXPECT_TRUE(script.stops.empty());
  ASSERT_EQ(cleaned.failures.size(), 1U);
  EXPECT_EQ(cleaned.failures.at(0).operation(), L"QueryAllTracesW");
}

}  // namespace
}  // namespace qi::etw
