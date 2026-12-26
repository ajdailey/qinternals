// Workers::Shutdown: each trigger, step order, a second trigger, stop during work, the console
// control path, and join expiry. The console and join-expiry cases run in a child process
// (test_support::RunThisExecutable): join expiry ends its process.

#include "qi/workers/shutdown.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <format>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "loader_lock_fixture.h"
#include "qi/native/console_control.h"
#include "qi/native/threads.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/emulation.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"
#include "test_util.h"

namespace qi::workers {
namespace {

using std::chrono::milliseconds;
using test_support::RecordingLogSink;
using test_util::WaitUntil;

// A child process ends well within this; past it RunThisExecutable ends the child.
constexpr milliseconds kChildBound{60000};
// Time a second Shutdown call gets to return early, which it must not.
constexpr milliseconds kSecondCallWindow{1000};
// The parity bar for join expiry: the 5 s join bound plus steps 4 and 5.
constexpr std::chrono::seconds kExpiryBound{6};

constexpr std::array kTriggers = {
    Trigger::kWindowClose,  Trigger::kFileExit,  Trigger::kCtrlC,          Trigger::kCtrlBreak,
    Trigger::kConsoleClose, Trigger::kLogoff,    Trigger::kSystemShutdown, Trigger::kEndSession,
    Trigger::kRunEnd,       Trigger::kFatalError};

// The DEBUG step lines, in order.
[[nodiscard]] std::vector<std::wstring> StepLines(RecordingLogSink& log) {
  std::vector<std::wstring> steps;
  for (const std::wstring& line : log.Lines()) {
    if (line.starts_with(L"DEBUG shutdown step")) {
      steps.push_back(line);
    }
  }
  return steps;
}

TEST(ShutdownTest, EachTriggerIsLoggedOnceWithTheSameSteps) {
  const std::vector<std::wstring> expected = {
      L"DEBUG shutdown step 1: stop new operations", L"DEBUG shutdown step 2: cancel",
      L"DEBUG shutdown step 3: join", L"DEBUG shutdown step 4: stop sessions",
      L"DEBUG shutdown step 5: release"};
  for (const Trigger trigger : kTriggers) {
    RecordingLogSink log;
    {
      Workers workers({}, log);
      static_cast<void>(workers.Submit(Pool::kIo, L"work", [](const std::stop_token& /*stop*/) {}));
      workers.Shutdown(trigger);
      workers.Shutdown(trigger);  // A later call on the same thread returns at once.
    }
    const std::wstring info = std::format(L"INFO shutdown: {}", TriggerName(trigger));
    EXPECT_EQ(log.Count(L"INFO shutdown: "), 1U) << info;
    EXPECT_EQ(log.Count(info), 1U) << info;
    EXPECT_EQ(StepLines(log), expected) << info;
  }
}

TEST(ShutdownTest, ConsoleEventsMapToTriggers) {
  EXPECT_EQ(TriggerFor(native::ConsoleEvent::kCtrlC), Trigger::kCtrlC);
  EXPECT_EQ(TriggerFor(native::ConsoleEvent::kCtrlBreak), Trigger::kCtrlBreak);
  EXPECT_EQ(TriggerFor(native::ConsoleEvent::kClose), Trigger::kConsoleClose);
  EXPECT_EQ(TriggerFor(native::ConsoleEvent::kLogoff), Trigger::kLogoff);
  EXPECT_EQ(TriggerFor(native::ConsoleEvent::kShutdown), Trigger::kSystemShutdown);
}

TEST(ShutdownTest, RegisteredStepsRunByPhaseInReverseRegistrationOrder) {
  RecordingLogSink log;
  std::vector<std::wstring> ran;
  {
    Workers workers({}, log);
    const auto step = [&ran](const wchar_t* name) {
      return [&ran, name] { ran.emplace_back(name); };
    };
    workers.AddShutdownStep(Phase::kRelease, L"log", step(L"log"));
    workers.AddShutdownStep(Phase::kStopSessions, L"etw", step(L"etw"));
    workers.AddShutdownStep(Phase::kRelease, L"cache", step(L"cache"));
    workers.AddShutdownStep(Phase::kCancel, L"trace", step(L"trace"));
    workers.AddShutdownStep(Phase::kStopNew, L"dispatcher", step(L"dispatcher"));
    workers.AddShutdownStep(Phase::kRelease, L"failing",
                            [] { throw std::runtime_error("planted failure"); });
    workers.Shutdown(Trigger::kRunEnd);
    workers.AddShutdownStep(Phase::kRelease, L"late", step(L"late"));  // Ignored.
  }
  EXPECT_EQ(ran, (std::vector<std::wstring>{L"dispatcher", L"trace", L"etw", L"cache", L"log"}));
  EXPECT_EQ(log.Count(L"ERROR shutdown step 5 (failing) failed: planted failure"), 1U);
}

// Ctrl+C, then console close while step 3 waits: the second call runs no second sequence and
// returns only after the first has finished, so its console handler cannot end the process
// mid-shutdown. The join is held until the second call has had kSecondCallWindow to return: a
// call that returns at once does so inside it, before step 5.
TEST(ShutdownTest, SecondTriggerDuringJoinWaitsForTheFirst) {
  RecordingLogSink log;
  Workers workers({}, log);
  std::binary_semaphore release(0);
  std::atomic<bool> started{false};
  static_cast<void>(workers.Submit(Pool::kIo, L"ignores-stop",
                                   [&release, &started](const std::stop_token& /*stop*/) {
                                     started = true;
                                     release.acquire();
                                   }));
  ASSERT_TRUE(WaitUntil([&started] { return started.load(); }));
  std::jthread first([&workers] { workers.Shutdown(Trigger::kCtrlC); });
  ASSERT_TRUE(WaitUntil([&log] { return log.Count(L"shutdown step 3") == 1; }));
  std::atomic<bool> calling{false};
  std::atomic<bool> returned{false};
  std::atomic<bool> returned_after_step5{false};
  std::jthread second([&workers, &log, &calling, &returned, &returned_after_step5] {
    calling = true;
    workers.Shutdown(Trigger::kConsoleClose);
    returned_after_step5 = log.Count(L"shutdown step 5") == 1;
    returned = true;
  });
  ASSERT_TRUE(WaitUntil([&calling] { return calling.load(); }));
  EXPECT_FALSE(WaitUntil([&returned] { return returned.load(); }, kSecondCallWindow));
  release.release();
  first.join();
  second.join();
  EXPECT_TRUE(returned_after_step5.load());
  EXPECT_EQ(log.Count(L"INFO shutdown: "), 1U);
  EXPECT_EQ(log.Count(L"INFO shutdown: Ctrl+C"), 1U);
  EXPECT_EQ(log.Count(L"shutdown step 1"), 1U);
}

TEST(ShutdownTest, ACallFromAStepReturnsAtOnce) {
  RecordingLogSink log;
  Workers workers({}, log);
  workers.AddShutdownStep(Phase::kRelease, L"reentrant",
                          [&workers] { workers.Shutdown(Trigger::kFatalError); });
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_EQ(log.Count(L"INFO shutdown: "), 1U);
}

TEST(ShutdownTest, ACallOnAWorkersThreadThrows) {
  RecordingLogSink log;
  Workers workers({}, log);
  const OperationHandle task = workers.Submit(
      Pool::kCpu, L"inside",
      [&workers](const std::stop_token& /*stop*/) { workers.Shutdown(Trigger::kRunEnd); });
  ASSERT_TRUE(test_util::WaitFinished(task));
  EXPECT_EQ(task.status(), OperationStatus::kFailed);
  EXPECT_EQ(log.Count(L"INFO shutdown: "), 0U);
  workers.Shutdown(Trigger::kRunEnd);
}

// A later call on a Workers thread, while the shutdown runs, throws instead of waiting for a
// join that waits for it.
TEST(ShutdownTest, ALaterCallOnAWorkersThreadThrows) {
  RecordingLogSink log;
  Workers workers({}, log);
  std::atomic<bool> go{false};
  std::atomic<bool> threw{false};
  static_cast<void>(workers.Submit(Pool::kIo, L"inside",
                                   [&workers, &go, &threw](const std::stop_token& /*stop*/) {
                                     while (!go.load()) {
                                       std::this_thread::yield();
                                     }
                                     try {
                                       workers.Shutdown(Trigger::kRunEnd);
                                     } catch (const std::logic_error&) {
                                       threw = true;
                                     }
                                   }));
  workers.AddShutdownStep(Phase::kStopNew, L"call from the task", [&go, &threw] {
    go = true;
    static_cast<void>(WaitUntil([&threw] { return threw.load(); }));
  });
  workers.Shutdown(Trigger::kWindowClose);
  EXPECT_TRUE(threw.load());
  EXPECT_EQ(log.Count(L"still running"), 0U);
}

TEST(ShutdownTest, DestructionWithoutShutdownIsAFatalErrorTrigger) {
  RecordingLogSink log;
  {
    const Workers workers({}, log);
  }
  EXPECT_EQ(log.Count(L"INFO shutdown: fatal error"), 1U);
}

// Shutdown while every kind of thread works: tasks that honor their token on both pools, a
// queued task, a dedicated loop, the timer and an idle terminable worker. Completes within the
// join bound (an expiry would end this process) with no qi- thread or handle left.
TEST(ShutdownTest, StopDuringWorkCancelsAndJoinsEveryThread) {
  RecordingLogSink log;
  {
    Workers warm_up({}, log);
    warm_up.Shutdown(Trigger::kRunEnd);
  }
  const test_support::HandleCountGuard guard;
  std::vector<OperationHandle> operations;
  {
    Workers workers({.cpu_threads = 2, .io_threads = 1}, log);
    std::atomic<int> running{0};
    const auto loop = [&running](const std::stop_token& stop) {
      ++running;
      while (!stop.stop_requested()) {
        std::this_thread::yield();
      }
    };
    operations.push_back(workers.Submit(Pool::kCpu, L"sort", loop));
    operations.push_back(workers.Submit(Pool::kCpu, L"filter", loop));
    operations.push_back(workers.Submit(Pool::kIo, L"enumerate", loop));
    operations.push_back(workers.Submit(Pool::kIo, L"queued", loop));
    operations.push_back(workers.Dedicated(L"test-consumer", loop));
    static_cast<void>(workers.Every(milliseconds(1), Pool::kCpu, L"refresh",
                                    [](const std::stop_token& /*stop*/) {}));
    static_cast<void>(workers.Terminable(L"test-names"));
    ASSERT_TRUE(WaitUntil([&running] { return running.load() == 4; }));
    workers.Shutdown(Trigger::kWindowClose);
  }
  for (const OperationHandle& operation : operations) {
    EXPECT_EQ(operation.status(), OperationStatus::kCanceled) << operation.name();
  }
  EXPECT_EQ(log.Count(L"still running"), 0U);
  EXPECT_TRUE(test_support::QiThreadsAfter(milliseconds(5000)).empty());
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
}

// A DedicatedUntilRelease thread keeps running through steps 2 and 3: a step-5 step still sees
// it running with its token not stopped. Its token stops after step 5, and the shutdown returns
// once it has ended, with no WARN.
TEST(ShutdownTest, AnUntilReleaseThreadOutlivesTheJoinAndStopsAfterStepFive) {
  RecordingLogSink log;
  std::atomic<bool> stopped_by_step5{false};
  {
    Workers workers({}, log);
    std::atomic<bool> started{false};
    const OperationHandle writer =
        workers.DedicatedUntilRelease(L"test-writer", [&started](const std::stop_token& stop) {
          started.store(true);
          while (!stop.stop_requested()) {
            std::this_thread::yield();
          }
        });
    ASSERT_TRUE(WaitUntil([&started] { return started.load(); }));
    workers.AddShutdownStep(Phase::kRelease, L"check", [&writer, &stopped_by_step5] {
      stopped_by_step5.store(writer.status() != OperationStatus::kRunning);
    });
    workers.Shutdown(Trigger::kRunEnd);
    EXPECT_EQ(writer.status(), OperationStatus::kCanceled);
  }
  EXPECT_FALSE(stopped_by_step5.load());
  EXPECT_EQ(log.Count(L"still running"), 0U);
  EXPECT_TRUE(test_support::QiThreadsAfter(milliseconds(5000)).empty());
}

// Child: a task that ignores its stop token outlives the join bound of `trigger`. The process logs
// a WARN line for it with its stack, runs steps 4 and 5, and ends with kShutdownIncompleteExitCode.
void RunIgnoresStopChild(Trigger trigger) {
  RecordingLogSink log(true);
  Workers workers({}, log);
  workers.AddShutdownStep(Phase::kStopSessions, L"sessions",
                          [&log] { log.Write(LogLevel::kInfo, L"test", L"sessions stopped"); });
  workers.AddShutdownStep(Phase::kRelease, L"log", [&log] {
    log.Write(LogLevel::kInfo, L"test", L"log flushed");
    std::fflush(stderr);
  });
  const OperationHandle task =
      workers.Submit(Pool::kIo, L"ignores-stop",
                     [](const std::stop_token& /*stop*/) { native::ParkCurrentThread(); });
  ASSERT_TRUE(WaitUntil([&task] { return task.status() == OperationStatus::kRunning; }));
  const auto start = std::chrono::steady_clock::now().time_since_epoch();
  std::fputws(std::format(L"shutdown-start {}\n", start.count()).c_str(), stderr);
  std::fflush(stderr);
  workers.Shutdown(trigger);
  ADD_FAILURE() << "the shutdown returned";
}

TEST(JoinExpiryChild, DISABLED_IgnoresStop) { RunIgnoresStopChild(Trigger::kRunEnd); }

TEST(JoinExpiryChild, DISABLED_IgnoresStopAtConsoleClose) {
  RunIgnoresStopChild(Trigger::kConsoleClose);
}

TEST(JoinExpiryChild, DISABLED_IgnoresStopAtLogoff) { RunIgnoresStopChild(Trigger::kLogoff); }

TEST(JoinExpiryChild, DISABLED_IgnoresStopAtSystemShutdown) {
  RunIgnoresStopChild(Trigger::kSystemShutdown);
}

TEST(JoinExpiryChild, DISABLED_IgnoresStopAtEndSession) {
  RunIgnoresStopChild(Trigger::kEndSession);
}

// The text after `prefix` to the end of its line in `output`; empty when `prefix` is missing.
[[nodiscard]] std::string ValueAfter(const std::string& output, const std::string& prefix) {
  const std::size_t at = output.find(prefix);
  if (at == std::string::npos) {
    return {};
  }
  const std::size_t begin = at + prefix.size();
  return output.substr(begin, output.find('\n', begin) - begin);
}

TEST(ShutdownTest, JoinExpiryReportsTheSurvivorAndEndsTheProcess) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"JoinExpiryChild", L"IgnoresStop"), kChildBound);
  ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
  const std::string& output = child->output;
  EXPECT_EQ(child->exit_code, kShutdownIncompleteExitCode) << output;
  const std::size_t warn =
      output.find("WARN shutdown: qi-io-1 still running after 5000 ms, task 'ignores-stop': ");
  const std::size_t step4 = output.find("DEBUG shutdown step 4: stop sessions");
  const std::size_t sessions = output.find("INFO sessions stopped");
  const std::size_t flushed = output.find("INFO log flushed");
  ASSERT_NE(warn, std::string::npos) << output;
  ASSERT_NE(flushed, std::string::npos) << output;
  EXPECT_LT(warn, step4) << output;
  EXPECT_LT(step4, sessions) << output;
  EXPECT_LT(sessions, flushed) << output;
  // The survivor's frames reach the task in this executable; under emulation, the unavailable
  // capture's error stands in place of the frames.
  const std::string stack = ValueAfter(output, "task 'ignores-stop': ");
  if (test_support::RunsEmulated()) {
    EXPECT_EQ(stack.rfind("stack capture unavailable under emulation; use the ARM64 build", 0), 0U)
        << stack;
    EXPECT_EQ(stack.find("+0x"), std::string::npos) << stack;
  } else {
    EXPECT_NE(stack.find("ntdll.dll+0x"), std::string::npos) << stack;
    EXPECT_NE(stack.find("qi_workers_test.exe+0x"), std::string::npos) << stack;
  }
  const std::string start = ValueAfter(output, "shutdown-start ");
  ASSERT_FALSE(start.empty()) << output;
  const std::chrono::steady_clock::time_point started{
      std::chrono::steady_clock::duration(std::stoll(start))};
  EXPECT_LT(child->ended - started, kExpiryBound);
}

// Windows can end the process about 5 s after these events: the sessions are stopped by then.
TEST(ShutdownTest, JoinExpiryLeavesTimeForTheSessionsWhereWindowsCanEndTheProcess) {
  constexpr std::chrono::seconds kSystemBound{5};
  for (const wchar_t* name : {L"IgnoresStopAtConsoleClose", L"IgnoresStopAtLogoff",
                              L"IgnoresStopAtSystemShutdown", L"IgnoresStopAtEndSession"}) {
    const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
        test_support::DisabledTestArguments(L"JoinExpiryChild", name), kChildBound);
    ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
    const std::string& output = child->output;
    EXPECT_EQ(child->exit_code, kShutdownIncompleteExitCode) << output;
    EXPECT_NE(output.find("WARN shutdown: qi-io-1 still running after 3000 ms"), std::string::npos)
        << output;
    EXPECT_NE(output.find("INFO sessions stopped"), std::string::npos) << output;
    const std::string start = ValueAfter(output, "shutdown-start ");
    ASSERT_FALSE(start.empty()) << output;
    const std::chrono::steady_clock::time_point started{
        std::chrono::steady_clock::duration(std::stoll(start))};
    EXPECT_LT(child->ended - started, kSystemBound);
  }
}

// Child: one thread parks in its start-up TLS callback holding the loader lock; another returns
// from its task and then cannot exit, since DLL_THREAD_DETACH needs that lock. Both are
// survivors: the join waits on thread handles, joins neither, and the process still ends with
// kShutdownIncompleteExitCode. The module list and stack capture run with the lock held.
TEST(JoinExpiryChild, DISABLED_LoaderLockHeld) {
  RecordingLogSink log(true);
  Workers workers({.cpu_threads = 1, .io_threads = 1}, log);
  workers.AddShutdownStep(Phase::kRelease, L"log", [&log] {
    log.Write(LogLevel::kInfo, L"test", L"log flushed");
    std::fflush(stderr);
  });
  const OperationHandle ends =
      workers.Submit(Pool::kIo, L"returns-on-stop", [](const std::stop_token& stop) {
        while (!stop.stop_requested()) {
          std::this_thread::yield();
        }
      });
  ASSERT_TRUE(WaitUntil([&ends] { return ends.status() == OperationStatus::kRunning; }));
  const Result<test_util::LockHold> park = test_util::LockHold::Create(std::nullopt);
  ASSERT_TRUE(park.has_value());
  test_util::ParkNextThreadStart(*park);
  static_cast<void>(workers.Submit(Pool::kCpu, L"never-runs", [](const std::stop_token&) {}));
  ASSERT_TRUE(park->holding.WaitFor(kChildBound));
  const auto start = std::chrono::steady_clock::now().time_since_epoch();
  std::fputws(std::format(L"shutdown-start {}\n", start.count()).c_str(), stderr);
  std::fflush(stderr);
  workers.Shutdown(Trigger::kRunEnd);
  ADD_FAILURE() << "the shutdown returned";
}

TEST(ShutdownTest, JoinExpiryWithTheLoaderLockHeldEndsTheProcess) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"JoinExpiryChild", L"LoaderLockHeld"), kChildBound);
  ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
  const std::string& output = child->output;
  EXPECT_EQ(child->exit_code, kShutdownIncompleteExitCode) << output;
  EXPECT_NE(output.find("WARN shutdown: qi-cpu-1 still running"), std::string::npos) << output;
  EXPECT_NE(output.find("WARN shutdown: qi-io-1 still running"), std::string::npos) << output;
  EXPECT_NE(output.find("INFO log flushed"), std::string::npos) << output;
  const std::string start = ValueAfter(output, "shutdown-start ");
  ASSERT_FALSE(start.empty()) << output;
  const std::chrono::steady_clock::time_point started{
      std::chrono::steady_clock::duration(std::stoll(start))};
  EXPECT_LT(child->ended - started, kExpiryBound);
}

// Starts a task with `start` on a thread parked before its body, cancels it, then lets the thread
// go: the stop always comes first. How often the task ran; -1 when the thread did not park.
[[nodiscard]] int RunsWhenStoppedFirst(OperationHandle (Workers::*start)(const std::wstring&,
                                                                         Task)) {
  RecordingLogSink log;
  Workers workers({}, log);
  const Result<test_util::LockHold> park = test_util::LockHold::Create(kChildBound);
  if (!park) {
    return -1;
  }
  std::atomic<int> runs{0};
  test_util::ParkNextThreadStart(*park);
  const OperationHandle task = (workers.*start)(L"parked", [&runs](const std::stop_token& stop) {
    EXPECT_TRUE(stop.stop_requested());
    ++runs;
  });
  const bool parked = park->holding.WaitFor(kChildBound);
  if (!parked) {
    test_util::DisarmThreadStartPark();
  }
  task.Cancel();
  park->release.Set();
  EXPECT_TRUE(WaitUntil([&task] { return task.status() == OperationStatus::kCanceled; }));
  workers.Shutdown(Trigger::kRunEnd);
  return parked ? runs.load() : -1;
}

// The log writer's queued lines would be lost if its task were skipped.
TEST(ShutdownTest, OnlyAnUntilReleaseTaskRunsWhenItsStopComesBeforeItsThread) {
  EXPECT_EQ(RunsWhenStoppedFirst(&Workers::DedicatedUntilRelease), 1);
  EXPECT_EQ(RunsWhenStoppedFirst(&Workers::Dedicated), 0);
}

// Child: a console control event from the system's handler thread runs the shutdown once; the
// main thread's end-of-run call then waits for it.
void RunConsoleEventChild(DWORD event, const wchar_t* trigger_name) {
  ASSERT_NE(SetConsoleCtrlHandler(nullptr, FALSE), 0);  // Ctrl+C can be ignored by inheritance.
  RecordingLogSink log(true);
  Workers workers({}, log);
  Result<native::ConsoleControlHandler> handler =
      native::ConsoleControlHandler::Install([&workers](native::ConsoleEvent console_event) {
        workers.Shutdown(TriggerFor(console_event));
      });
  ASSERT_TRUE(handler.has_value()) << ::testing::PrintToString(handler.error().ToString());
  ASSERT_NE(GenerateConsoleCtrlEvent(event, 0), 0);
  const std::wstring line = std::format(L"INFO shutdown: {}", trigger_name);
  ASSERT_TRUE(WaitUntil([&log, &line] { return log.Count(line) == 1; }));
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_EQ(log.Count(L"shutdown step 5"), 1U);
  EXPECT_EQ(log.Count(L"INFO shutdown: "), 1U);
}

TEST(ConsoleEventChild, DISABLED_CtrlC) { RunConsoleEventChild(CTRL_C_EVENT, L"Ctrl+C"); }

TEST(ConsoleEventChild, DISABLED_CtrlBreak) {
  RunConsoleEventChild(CTRL_BREAK_EVENT, L"Ctrl+Break");
}

void ExpectConsoleChildPasses(const wchar_t* name, const char* line) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"ConsoleEventChild", name), kChildBound);
  ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
  EXPECT_EQ(child->exit_code, 0U) << child->output;
  EXPECT_NE(child->output.find(line), std::string::npos) << child->output;
}

TEST(ShutdownTest, CtrlCThroughTheConsoleHandler) {
  ExpectConsoleChildPasses(L"CtrlC", "INFO shutdown: Ctrl+C");
}

TEST(ShutdownTest, CtrlBreakThroughTheConsoleHandler) {
  ExpectConsoleChildPasses(L"CtrlBreak", "INFO shutdown: Ctrl+Break");
}

}  // namespace
}  // namespace qi::workers
