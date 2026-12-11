// Lifecycle stress: Workers created, given work of every kind and shut down 1,000 times.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/terminable.h"
#include "qi/workers/workers.h"

namespace qi::workers {
namespace {

constexpr int kCycles = 1000;

void Cycle(LogSink& log) {
  Workers workers({.cpu_threads = 2, .io_threads = 2}, log);
  const auto until_stopped = [](const std::stop_token& stop) {
    while (!stop.stop_requested()) {
      std::this_thread::yield();
    }
  };
  static_cast<void>(workers.Submit(Pool::kCpu, L"sort", [](const std::stop_token& /*stop*/) {}));
  static_cast<void>(workers.Submit(Pool::kIo, L"enumerate", until_stopped));
  static_cast<void>(
      workers.Submit(Pool::kIo, L"lazy", [](const std::stop_token& /*stop*/) {}, Priority::kLazy));
  static_cast<void>(workers.Dedicated(L"test-consumer", until_stopped));
  static_cast<void>(workers.DedicatedAbandonable(L"test-sid", until_stopped));
  static_cast<void>(workers.Every(std::chrono::milliseconds(1), Pool::kCpu, L"refresh",
                                  [](const std::stop_token& /*stop*/) {}));
  TerminableWorker& names = workers.Terminable(L"test-names");
  static_cast<void>(workers.Submit(Pool::kIo, L"names", [&names](const std::stop_token& /*stop*/) {
    static_cast<void>(names.Call([](InCall& in_call) { in_call.Run([]() noexcept {}); }));
  }));
  workers.Shutdown(Trigger::kRunEnd);
}

TEST(LifecycleTest, ThousandSubmitAndShutdownCyclesLeaveNoThreadOrHandle) {
  test_support::RecordingLogSink log;
  Cycle(log);  // Warm-up: the first threads and events leave cached handles.
  const test_support::HandleCountGuard guard;
  for (int cycle = 0; cycle < kCycles; ++cycle) {
    Cycle(log);
  }
  EXPECT_EQ(log.Count(L"still running"), 0U);
  EXPECT_EQ(log.Count(L"ERROR"), 0U);
  EXPECT_EQ(test_support::QiThreadsAfter(std::chrono::milliseconds(5000)),
            std::vector<std::wstring>{});
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
}

}  // namespace
}  // namespace qi::workers
