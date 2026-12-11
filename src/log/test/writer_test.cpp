// The qi-log writer stuck inside a file write: logging threads keep going and count what the full
// queue drops, and the shutdown still ends the process within its bound, with and without a join
// expiry (child processes, since both end their process with kShutdownIncompleteExitCode).

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <format>
#include <memory>
#include <stop_token>
#include <string>
#include <thread>

#include "qi/log/log.h"
#include "qi/native/system_info.h"
#include "qi/native/threads.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"
#include "written_log.h"

namespace qi::log {
namespace {

using test_util::FakeLogFiles;
using test_util::WrittenLog;

constexpr std::chrono::milliseconds kChildBound{60000};
// The join-expiry parity bar: the 5 s join bound, then steps 4 and 5 and the 500 ms wait for the
// writer.
constexpr std::chrono::seconds kExpiryBound{6};
constexpr std::size_t kLineLength = 1000;
constexpr std::size_t kLines = (kQueueCharacters / kLineLength) + 100;
constexpr const wchar_t* kLogsVariable = L"QI_TEST_LOGS";

TEST(WriterTest, LoggingNeverWaitsOnAStuckWriterAndAFullQueueCountsLostLines) {
  const test_support::ScopedTempDir dir;
  const auto files = std::make_shared<FakeLogFiles>(FakeLogFiles::Mode::kStall, 0);
  WrittenLog written({.files = files});
  Log& log = written.log();
  log.DiscardPending();
  // Released on every exit, a failed assertion included: a parked writer would end this
  // executable with 70 at the shutdown.
  const auto release = wil::scope_exit([&files]() noexcept { files->Release(); });
  ASSERT_TRUE(log.AttachFile(test_util::Hold(dir.path()), L"qi"));
  ASSERT_TRUE(files->WaitStalled());  // The attach line's write.
  const std::uint64_t lost = log.LostLines();
  // Every call returns while the writer stays inside its write.
  for (std::size_t i = 0; i < kLines; ++i) {
    log.Write(LogLevel::kInfo, L"test", std::wstring(kLineLength, L'q'));
  }
  EXPECT_GT(log.LostLines(), lost);
  EXPECT_EQ(log.RecentLines().size(), kRecentLineCount);
}

// Child: the writer parks in a file write; the shutdown then waits 500 ms for it after step 5
// and ends the process.
void RunStuckWriterChild(bool join_expiry) {
  const Result<std::wstring> logs = native::EnvironmentVariable(kLogsVariable);
  ASSERT_TRUE(logs);
  const auto files = std::make_shared<FakeLogFiles>(FakeLogFiles::Mode::kPark, 0);
  Log log({.to_stderr = true, .files = files});
  workers::Workers workers({}, log);
  static_cast<void>(workers.DedicatedUntilRelease(
      L"log", [&log](const std::stop_token& stop) { log.RunWriter(stop); }));
  workers.AddShutdownStep(workers::Phase::kRelease, L"log", [&log] { log.Close(); });
  log.DiscardPending();
  ASSERT_TRUE(log.AttachFile(test_util::Hold(*logs), L"qi"));
  ASSERT_TRUE(files->WaitStalled());
  if (join_expiry) {
    const workers::OperationHandle task =
        workers.Submit(workers::Pool::kIo, L"ignores-stop",
                       [](const std::stop_token& /*stop*/) { native::ParkCurrentThread(); });
    // Running, so step 2 cannot cancel it before it starts.
    const auto deadline = std::chrono::steady_clock::now() + test_util::kWriteBound;
    while (task.status() != workers::OperationStatus::kRunning &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    ASSERT_EQ(task.status(), workers::OperationStatus::kRunning);
  }
  const auto start = std::chrono::steady_clock::now().time_since_epoch();
  std::fputws(std::format(L"shutdown-start {}\n", start.count()).c_str(), stderr);
  std::fflush(stderr);
  workers.Shutdown(workers::Trigger::kRunEnd);
  ADD_FAILURE() << "the shutdown returned";
}

TEST(StuckWriterChild, DISABLED_Shutdown) { RunStuckWriterChild(false); }
TEST(StuckWriterChild, DISABLED_JoinExpiry) { RunStuckWriterChild(true); }

// Runs a child and checks its exit code, the WARN line it must print and the time from
// shutdown-start to its end.
void ExpectBoundedEnd(const wchar_t* name, const std::string& warn) {
  const test_support::ScopedTempDir dir;
  ASSERT_NE(SetEnvironmentVariableW(kLogsVariable, dir.path().c_str()), 0);
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"StuckWriterChild", name), kChildBound);
  ASSERT_NE(SetEnvironmentVariableW(kLogsVariable, nullptr), 0);
  ASSERT_TRUE(child) << child.error().ToString();
  const std::string& output = child->output;
  EXPECT_EQ(child->exit_code, workers::kShutdownIncompleteExitCode) << output;
  EXPECT_NE(output.find(warn), std::string::npos) << output;
  const std::size_t at = output.find("shutdown-start ");
  ASSERT_NE(at, std::string::npos) << output;
  const std::size_t begin = at + std::string("shutdown-start ").size();
  const std::chrono::steady_clock::time_point started{std::chrono::steady_clock::duration(
      std::stoll(output.substr(begin, output.find('\n', begin) - begin)))};
  EXPECT_LT(child->ended - started, kExpiryBound);
}

TEST(WriterTest, AStuckWriterEndsTheShutdownWithinItsBound) {
  ExpectBoundedEnd(L"Shutdown", "shutdown: qi-log still running 500 ms after step 5");
}

TEST(WriterTest, AStuckWriterDoesNotHoldUpAJoinExpiry) {
  ExpectBoundedEnd(L"JoinExpiry", "shutdown: qi-io-1 still running after 5000 ms");
}

}  // namespace
}  // namespace qi::log
