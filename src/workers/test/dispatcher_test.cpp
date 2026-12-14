// Generations and the dispatchers: ManualDispatcher (controller tests) and ConsoleDispatcher.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <vector>

#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/console_dispatcher.h"
#include "qi/workers/generation.h"
#include "qi/workers/workers.h"
#include "test_util.h"

namespace qi::workers {
namespace {

using std::chrono::milliseconds;
using test_support::ManualDispatcher;
using test_support::RecordingLogSink;

TEST(ManualDispatcherTest, RunsTasksInOrderOnTheDrainingThread) {
  ManualDispatcher dispatcher;
  std::vector<int> order;
  dispatcher.Post(L"mock task", [&order] { order.push_back(1); });
  dispatcher.Post(L"mock task", [&order, &dispatcher] {
    order.push_back(2);
    dispatcher.Post(L"mock task", [&order] { order.push_back(3); });  // Waits for the next drain.
  });
  EXPECT_EQ(dispatcher.Drain(), 2U);
  EXPECT_EQ(order, (std::vector<int>{1, 2}));
  EXPECT_EQ(dispatcher.Drain(), 1U);
  EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
}

TEST(ManualDispatcherTest, DropsQueuedAndLaterTasksAfterClose) {
  ManualDispatcher dispatcher;
  int ran = 0;
  dispatcher.Post(L"mock task", [&ran] { ++ran; });
  dispatcher.Close();
  dispatcher.Post(L"mock task", [&ran] { ++ran; });
  EXPECT_EQ(dispatcher.Drain(), 0U);
  EXPECT_EQ(ran, 0);
}

TEST(ManualDispatcherTest, ATaskThatClosesDropsTheRestOfTheDrain) {
  ManualDispatcher dispatcher;
  int ran = 0;
  dispatcher.Post(L"mock task", [&dispatcher] { dispatcher.Close(); });
  dispatcher.Post(L"mock task", [&ran] { ++ran; });
  EXPECT_EQ(dispatcher.Drain(), 1U);
  EXPECT_EQ(ran, 0);
}

TEST(ManualDispatcherTest, ADrainOffTheControllerThreadThrows) {
  ManualDispatcher dispatcher;
  EXPECT_EQ(dispatcher.Drain(), 0U);
  bool threw = false;
  std::jthread other([&dispatcher, &threw] {
    try {
      static_cast<void>(dispatcher.Drain());
    } catch (const std::logic_error&) {
      threw = true;
    }
  });
  other.join();
  EXPECT_TRUE(threw);
}

// A controller that applies a worker's result only while its generation is current.
class FakeController {
 public:
  FakeController(Workers& workers, Dispatcher& dispatcher) noexcept
      : workers_(&workers), dispatcher_(&dispatcher) {}

  void Start(int value) {
    const std::uint64_t generation = generation_.Next();
    workers_->Submit(Pool::kIo, L"fake",
                     [this, generation, value](const std::stop_token& /*stop*/) {
                       dispatcher_->Post(L"mock task", [this, generation, value] {
                         if (generation_.IsCurrent(generation)) {
                           applied_.push_back(value);
                         }
                       });
                     });
  }

  [[nodiscard]] const std::vector<int>& applied() const noexcept { return applied_; }

 private:
  Workers* workers_;
  Dispatcher* dispatcher_;
  Generation generation_;
  std::vector<int> applied_;
};

TEST(GenerationTest, ResultOfAnEarlierGenerationIsDropped) {
  RecordingLogSink log;
  Workers workers({}, log);
  ManualDispatcher dispatcher;
  FakeController controller(workers, dispatcher);
  controller.Start(1);
  controller.Start(2);
  ASSERT_TRUE(test_util::WaitUntil([&dispatcher] { return dispatcher.queued() == 2; }));
  EXPECT_EQ(dispatcher.Drain(), 2U);
  EXPECT_EQ(controller.applied(), std::vector<int>{2});
  workers.Shutdown(Trigger::kRunEnd);
}

TEST(GenerationTest, ResultAfterTheDispatcherClosedIsDropped) {
  RecordingLogSink log;
  Workers workers({}, log);
  ManualDispatcher dispatcher;
  workers.AddShutdownStep(Phase::kStopNew, L"dispatcher", [&dispatcher] { dispatcher.Close(); });
  FakeController controller(workers, dispatcher);
  controller.Start(1);
  ASSERT_TRUE(dispatcher.WaitForPost(milliseconds(5000)));
  workers.Shutdown(Trigger::kRunEnd);
  EXPECT_EQ(dispatcher.Drain(), 0U);
  EXPECT_TRUE(controller.applied().empty());
}

TEST(ConsoleDispatcherTest, RunsPostedTasksUntilClose) {
  RecordingLogSink log;
  Workers workers({}, log);
  ConsoleDispatcher dispatcher;
  std::vector<int> order;
  workers.Submit(Pool::kIo, L"post", [&dispatcher, &order](const std::stop_token& /*stop*/) {
    for (int i = 1; i <= 3; ++i) {
      dispatcher.Post(L"mock task", [&order, i] { order.push_back(i); });
    }
    dispatcher.Post(L"mock task", [&dispatcher] { dispatcher.Close(); });
    dispatcher.Post(L"mock task",
                    [&order] { order.push_back(4); });  // Dropped by the Close before it.
  });
  dispatcher.Run();
  EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
  dispatcher.Run();  // Returns at once once closed.
  workers.Shutdown(Trigger::kRunEnd);
}

}  // namespace
}  // namespace qi::workers
