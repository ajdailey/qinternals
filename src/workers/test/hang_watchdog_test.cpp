// The test hang watchdog (qi::test_main), in a child process it ends.

#include "qi/test_main/hang_watchdog.h"

#include <gtest/gtest.h>

#include <chrono>
#include <string>

#include "qi/native/threads.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/emulation.h"

namespace qi::test_main {
namespace {

// Child: blocks for good, so the watchdog's 1 s limit ends it.
TEST(HangWatchdogChild, DISABLED_Hangs) { native::ParkCurrentThread(); }

TEST(HangWatchdogTest, EndsAHungTestWithEveryThreadStack) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"HangWatchdogChild", L"Hangs") + L" --qi_hang_seconds=1",
      std::chrono::milliseconds(60000));
  ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
  const std::string& output = child->output;
  EXPECT_EQ(child->exit_code, kHangExitCode) << output;
  EXPECT_NE(output.find("hang watchdog: HangWatchdogChild.DISABLED_Hangs ran past 1 s"),
            std::string::npos)
      << output;
  if (test_support::RunsEmulated()) {
    EXPECT_NE(output.find("stack capture unavailable under emulation; use the ARM64 build"),
              std::string::npos)
        << output;
    EXPECT_EQ(output.find("+0x"), std::string::npos) << output;
    return;
  }
  // The test's own thread is parked inside this executable.
  EXPECT_NE(output.find("qi_workers_test.exe+0x"), std::string::npos) << output;
}

}  // namespace
}  // namespace qi::test_main
