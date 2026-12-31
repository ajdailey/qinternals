// The shell services' calls that another program can hold: each open, Open File Location and
// Restart as Administrator, their answers, and a shutdown during each.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/services/operation.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"
#include "shell_services_fixture.h"

namespace qi::services {
namespace {

TEST(ShellLaunchTest, OpenFileLocationShowsTheFileOrSaysWhyNot) {
  constexpr std::uint32_t kErrorFileNotFound = 2;
  const std::wstring file = L"C:\\mock, folder\\a /select b.dll";
  Harness harness;
  Received<void> shown;
  static_cast<void>(harness.services().files->OpenFileLocation(file, kGeneration, harness.Guard(),
                                                               harness.Record(shown)));
  harness.DrainUntil(shown);
  ASSERT_TRUE(shown.result && *shown.result);
  EXPECT_EQ(shown.busy_at_completion, 0U);
  EXPECT_EQ(harness.launcher().shown(), std::vector<std::wstring>{file}) << "unchanged";

  harness.launcher().Answer(Error::Win32(kErrorFileNotFound, L"mock show"), nullptr);
  Received<void> failed;
  static_cast<void>(harness.services().files->OpenFileLocation(file, kGeneration, harness.Guard(),
                                                               harness.Record(failed)));
  harness.DrainUntil(failed);
  EXPECT_EQ(ErrorCode(failed.result), kErrorFileNotFound);
}

// A server that does not answer holds one thread: a second location fails at once while it does,
// the waiting task gives up at the shutdown, and the thread is left behind without a survivor of
// the join.
TEST(ShellLaunchTest, ABlockedFileLocationHoldsOneThreadAndNotTheShutdown) {
  constexpr std::uint32_t kErrorBusy = 170;
  const std::wstring file = L"\\\\mockserver\\share\\a.dll";
  std::shared_ptr<FakeLauncher> launcher;
  {
    Harness harness;
    launcher = harness.shared_launcher();
    launcher->HoldCalls();
    Received<void> blocked;
    const Ticket first = harness.services().files->OpenFileLocation(
        file, kGeneration, harness.Guard(), harness.Record(blocked));
    ASSERT_TRUE(launcher->WaitCalled(kBound));
    Received<void> refused;
    static_cast<void>(harness.services().files->OpenFileLocation(file, kGeneration, harness.Guard(),
                                                                 harness.Record(refused)));
    harness.DrainUntil(refused);
    EXPECT_EQ(ErrorCode(refused.result), kErrorBusy);
    EXPECT_EQ(blocked.calls, 0);

    const std::uint64_t warnings = harness.log().WarningCount();
    const auto start = std::chrono::steady_clock::now();
    harness.Shutdown();
    EXPECT_LT(std::chrono::steady_clock::now() - start, workers::kDefaultJoinBound);
    static_cast<void>(harness.dispatcher().Drain());
    EXPECT_EQ(blocked.calls, 1);
    EXPECT_EQ(ErrorCode(blocked.result), kErrorCancelled);
    EXPECT_EQ(harness.busy(), 0U);
    EXPECT_EQ(harness.log().WarningCount(), warnings) << "no survivor of the join";
    EXPECT_EQ(test_support::QiThreadNames(), std::vector<std::wstring>{L"qi-launch"});
  }
  launcher->ReleaseCall();
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  EXPECT_EQ(launcher->shown(), std::vector<std::wstring>{file});
}

// A shell that does not answer holds neither an I/O thread nor the shutdown, whichever service asks
// it to open something; meanwhile it is asked nothing else.
TEST(ShellLaunchTest, ABlockedOpenHoldsNoIoThreadAndNotTheShutdown) {
  constexpr std::uint32_t kErrorBusy = 170;
  using Open = std::function<Ticket(ShellServices&, BusyGuard, Completion<void>)>;
  const test_support::ScopedTempDir cache;
  const std::vector<Open> opens{
      [](ShellServices& services, BusyGuard busy, Completion<void> done) {
        return services.log->OpenLogFolder(kGeneration, std::move(busy), std::move(done));
      },
      [](ShellServices& services, BusyGuard busy, Completion<void> done) {
        return services.about->OpenProjectPage(kGeneration, std::move(busy), std::move(done));
      },
      [&cache](ShellServices& services, BusyGuard busy, Completion<void> done) {
        return services.symbols->OpenCache((cache.path() / L"Symbols").wstring(), kGeneration,
                                           std::move(busy), std::move(done));
      },
      [](ShellServices& services, BusyGuard busy, Completion<void> done) {
        return services.files->OpenFileLocation(L"C:\\mock\\a.dll", kGeneration, std::move(busy),
                                                std::move(done));
      }};
  for (const Open& open : opens) {
    std::shared_ptr<FakeLauncher> launcher;
    {
      Harness harness(true, nullptr, nullptr, {.io_threads = 1});
      launcher = harness.shared_launcher();
      launcher->HoldCalls();
      Received<void> blocked;
      static_cast<void>(open(harness.services(), harness.Guard(), harness.Record(blocked)));
      ASSERT_TRUE(launcher->WaitCalled(kBound));
      Received<AboutLines> about;
      static_cast<void>(
          harness.services().about->ReadAbout(kGeneration, harness.Guard(), harness.Record(about)));
      harness.DrainUntil(about);
      EXPECT_TRUE(about.result && *about.result) << "the only I/O thread is free";
      for (const Open& other : opens) {
        Received<void> refused;
        static_cast<void>(other(harness.services(), harness.Guard(), harness.Record(refused)));
        harness.DrainUntil(refused);
        EXPECT_EQ(ErrorCode(refused.result), kErrorBusy);
      }
      EXPECT_EQ(blocked.calls, 0);
      const std::uint64_t warnings = harness.log().WarningCount();
      harness.Shutdown();
      static_cast<void>(harness.dispatcher().Drain());
      EXPECT_EQ(blocked.calls, 1);
      EXPECT_EQ(ErrorCode(blocked.result), kErrorCancelled);
      EXPECT_EQ(harness.busy(), 0U);
      EXPECT_EQ(harness.log().WarningCount(), warnings) << "no survivor of the join";
      EXPECT_EQ(test_support::QiThreadNames(), std::vector<std::wstring>{L"qi-launch"});
    }
    launcher->ReleaseCall();
    EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
    EXPECT_EQ(launcher->opened().size() + launcher->shown().size(), 1U);
  }
}

TEST(ShellLaunchTest, RestartReportsWhatTheElevatedInstanceDid) {
  constexpr std::uint32_t kErrorProcessAborted = 1067;
  constexpr std::uint32_t kErrorTimeout = 1460;
  constexpr std::size_t kNameLength = 32;
  Harness harness;
  const auto restart = [&harness](std::optional<Error> error, void* process) {
    harness.launcher().Answer(std::move(error), process);
    Received<void> received;
    static_cast<void>(harness.services().restart->Restart(kGeneration, harness.Guard(),
                                                          harness.Record(received)));
    harness.DrainUntil(received);
    return ErrorCode(received.result);
  };
  const std::uint64_t warnings = harness.log().WarningCount();
  EXPECT_EQ(restart(Error::Win32(kErrorCancelled, L"mock prompt"), nullptr), kErrorCancelled);
  EXPECT_EQ(harness.log().WarningCount(), warnings + 1) << "a declined prompt is logged";
  EXPECT_EQ(restart(std::nullopt, nullptr), kErrorTimeout);
  // A signaled event stands in for a process that ended.
  const wil::unique_handle ended(CreateEventW(nullptr, TRUE, TRUE, nullptr));
  ASSERT_TRUE(ended);
  EXPECT_EQ(restart(std::nullopt, ended.get()), kErrorProcessAborted);

  const std::vector<std::wstring> elevated = harness.launcher().elevated();
  ASSERT_EQ(elevated.size(), 3U);
  const std::wstring arguments = L"-d \"mock level\" --restart-event ";
  EXPECT_TRUE(elevated.front().starts_with(arguments)) << elevated.front();
  EXPECT_EQ(elevated.front().size(), arguments.size() + kNameLength);
  EXPECT_NE(elevated.at(0), elevated.at(1)) << "each launch has an event of its own";
}

// A program that ends while the administrator prompt is open: the shutdown leaves the prompt's
// thread behind and returns, and the restart completes once, canceled. The thread ends when the
// prompt is answered, after the services and Workers are gone.
TEST(ShellLaunchTest, AnOpenPromptDoesNotHoldTheShutdown) {
  std::shared_ptr<FakeLauncher> launcher;
  {
    Harness harness;
    launcher = harness.shared_launcher();
    launcher->HoldCalls();
    const std::uint64_t warnings = harness.log().WarningCount();
    Received<void> received;
    static_cast<void>(harness.services().restart->Restart(kGeneration, harness.Guard(),
                                                          harness.Record(received)));
    ASSERT_TRUE(launcher->WaitCalled(kBound));
    const auto start = std::chrono::steady_clock::now();
    harness.Shutdown();
    EXPECT_LT(std::chrono::steady_clock::now() - start, workers::kDefaultJoinBound);
    static_cast<void>(harness.dispatcher().Drain());
    EXPECT_EQ(received.calls, 1);
    EXPECT_EQ(ErrorCode(received.result), kErrorCancelled);
    EXPECT_EQ(harness.busy(), 0U);
    EXPECT_EQ(harness.log().WarningCount(), warnings) << "no survivor of the join";
    EXPECT_EQ(test_support::QiThreadNames(), std::vector<std::wstring>{L"qi-elevate"});
  }
  launcher->ReleaseCall();
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  EXPECT_EQ(launcher->elevated().size(), 1U);
}

}  // namespace
}  // namespace qi::services
