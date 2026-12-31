// Workers::AddReleaseWork: when it runs, what the log gets, and a call in it that does not end.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/native/threads.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"
#include "test_util.h"

namespace qi::workers {
namespace {

using std::chrono::milliseconds;
using test_support::RecordingLogSink;
using test_util::WaitUntil;

// Generous: only a defect reaches it.
constexpr milliseconds kBound{30000};
constexpr milliseconds kShort{1000};

TEST(ReleaseWorkTest, ItRunsAfterTheJoinAndBeforeTheLogCloses) {
  RecordingLogSink log;
  Workers workers({}, log);
  std::atomic<bool> joined{false};
  const OperationHandle task = workers.Dedicated(L"mock", [&joined](const std::stop_token& stop) {
    while (!stop.stop_requested()) {
      std::this_thread::yield();
    }
    joined.store(true);
  });
  ASSERT_TRUE(WaitUntil([&task] { return task.status() == OperationStatus::kRunning; }));
  std::vector<std::wstring> order;
  workers.AddShutdownStep(Phase::kRelease, L"log", [&order] { order.emplace_back(L"log"); });
  workers.AddReleaseWork(L"mock-file", [&]() -> ReleaseWork {
    EXPECT_TRUE(joined.load());
    return [&order](LogSink& sink) {
      order.emplace_back(L"file");
      sink.Write(LogLevel::kWarn, L"mock", L"written");
    };
  });
  workers.AddReleaseWork(L"mock-idle", [] { return ReleaseWork(); });
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_EQ(order, (std::vector<std::wstring>{L"file", L"log"}));
  EXPECT_EQ(log.Count(L"WARN written"), 1U);
  EXPECT_EQ(log.Count(L"still running"), 0U);
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
}

// The one that does not end keeps neither the other nor the shutdown, and its later log line goes
// nowhere: the program's sink is destroyed (ASan in the asan preset reports a write to it).
TEST(ReleaseWorkTest, OneThatDoesNotEndIsLeftWithinTheShutdownsTime) {
  for (const Trigger trigger : {Trigger::kWindowClose, Trigger::kConsoleClose}) {
    auto log = std::make_unique<RecordingLogSink>();
    const auto gate = std::make_shared<std::binary_semaphore>(0);
    const auto other = std::make_shared<std::atomic<bool>>(false);
    {
      // The bound of the other kind of trigger is one the test would notice.
      const bool console = trigger == Trigger::kConsoleClose;
      Workers workers({.join_bound = console ? 2 * kBound : kShort,
                       .system_end_join_bound = console ? kShort : 2 * kBound},
                      *log);
      workers.AddReleaseWork(L"mock-file",
                             [other] { return [other](LogSink& /*log*/) { other->store(true); }; });
      workers.AddReleaseWork(L"mock-held", [gate] {
        return [gate](LogSink& sink) {
          gate->acquire();  // Stands for a server that does not answer.
          sink.Write(LogLevel::kWarn, L"mock", L"late");
        };
      });
      const auto start = std::chrono::steady_clock::now();
      workers.Shutdown(trigger);
      EXPECT_LT(std::chrono::steady_clock::now() - start, kBound);
    }
    EXPECT_TRUE(WaitUntil([&other] { return other->load(); }, kBound));
    EXPECT_EQ(log->Count(L"INFO shutdown: qi-mock-held still running"), 1U);
    EXPECT_EQ(log->Count(L"WARN"), 0U);
    log.reset();
    gate->release();
    EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  }
}

// Run in a child process: a thread that outlives the join ends it.
TEST(ReleaseWorkChild, DISABLED_AfterASurvivor) {
  constexpr milliseconds kWork{100};  // A disk's; less than Config::release_work_least.
  RecordingLogSink log;
  Workers workers({.join_bound = kShort}, log);
  workers.AddReleaseWork(L"mock-file", [kWork] {
    return [kWork](LogSink& /*log*/) {
      std::this_thread::sleep_for(kWork);
      std::fputws(L"mock work done\n", stderr);
      std::fflush(stderr);
    };
  });
  const OperationHandle task =
      workers.Submit(Pool::kIo, L"ignores-stop",
                     [](const std::stop_token& /*stop*/) { native::ParkCurrentThread(); });
  ASSERT_TRUE(WaitUntil([&task] { return task.status() == OperationStatus::kRunning; }));
  workers.Shutdown(Trigger::kRunEnd);
  ADD_FAILURE() << "the shutdown returned";
}

TEST(ReleaseWorkTest, AThreadThatOutlivesTheJoinLeavesItTime) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"ReleaseWorkChild", L"AfterASurvivor"), kBound);
  ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
  EXPECT_EQ(child->exit_code, kShutdownIncompleteExitCode) << child->output;
  EXPECT_NE(child->output.find("mock work done"), std::string::npos) << child->output;
}

TEST(ReleaseWorkTest, OneThatThrowsIsLoggedAndTheShutdownGoesOn) {
  RecordingLogSink log;
  Workers workers({}, log);
  std::atomic<bool> other{false};
  workers.AddReleaseWork(L"mock-file",
                         [&other] { return [&other](LogSink& /*log*/) { other.store(true); }; });
  workers.AddReleaseWork(L"mock-throws", [] {
    return [](LogSink& /*log*/) { throw std::runtime_error("mock work"); };
  });
  workers.AddReleaseWork(L"mock-prepare",
                         []() -> ReleaseWork { throw std::runtime_error("mock prepare"); });
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_TRUE(other.load());
  EXPECT_EQ(log.Count(L"mock work"), 1U);
  EXPECT_EQ(log.Count(L"mock prepare"), 1U);
}

}  // namespace
}  // namespace qi::workers
