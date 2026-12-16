// RunTask with an operation stopped before its task starts, both ways.

#include "task_wrapper.h"

#include <gtest/gtest.h>

#include <stop_token>

#include "operation.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/operation.h"

namespace qi::workers::detail {
namespace {

// How often the body ran, and whether its token was stopped.
struct Seen {
  int runs = 0;
  bool stopped = false;
};

[[nodiscard]] Seen RunStopped(StoppedBefore stopped) {
  test_support::RecordingLogSink log;
  Operation operation(L"task", std::stop_token());
  operation.source.request_stop();
  Seen seen;
  TaskBody body = [&seen](const std::stop_token& stop) {
    ++seen.runs;
    seen.stopped = stop.stop_requested();
  };
  RunTask(operation, body, false, stopped, log);
  EXPECT_EQ(operation.status.load(), OperationStatus::kCanceled);
  return seen;
}

TEST(TaskWrapperTest, AStoppedTaskIsSkipped) {
  EXPECT_EQ(RunStopped(StoppedBefore::kSkip).runs, 0);
}

// The log writer's case: its thread first runs after the shutdown stopped it, with lines queued.
TEST(TaskWrapperTest, AStoppedTaskThatMustFinishItsWorkRuns) {
  const Seen seen = RunStopped(StoppedBefore::kRun);
  EXPECT_EQ(seen.runs, 1);
  EXPECT_TRUE(seen.stopped);
}

}  // namespace
}  // namespace qi::workers::detail
