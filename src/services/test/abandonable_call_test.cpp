// AbandonableCall's two sides, each made on the test's thread: the answer, a call that throws, a
// task that gives up during the call and before it, and what the call holds gone before the answer.

#include "abandonable_call.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <utility>

#include "delivery.h"
#include "qi/common/expected.h"
#include "qi/services/launcher.h"
#include "qi/services/operation.h"

namespace qi::services::detail {
namespace {

class AbandonableCallTest : public ::testing::Test {
 protected:
  [[nodiscard]] AbandonableCall<OwnedProcess>& call() { return *call_; }
  void ReleaseCall() { call_.reset(); }
  // Runs inside the call, which then gives a process whose close is counted.
  void During(std::function<void()> work) { *during_ = std::move(work); }
  [[nodiscard]] int calls() const noexcept { return calls_; }
  [[nodiscard]] int closed() const noexcept { return closed_; }
  // The code of what Wait gave: 0 for a process, which is closed at once.
  [[nodiscard]] std::uint32_t Wait() {
    const Result<OwnedProcess> process = call_->Wait();
    return process ? 0 : process.error().code();
  }
  // Stops the waiting task.
  void Stop() { stop_.request_stop(); }
  // Whether the call still holds what it was made with.
  [[nodiscard]] bool held() const { return during_.use_count() > 1; }

 private:
  [[nodiscard]] Result<OwnedProcess> Open(const std::function<void()>& during) {
    ++calls_;
    if (during) {
      during();
    }
    return OwnedProcess(&closed_, [](void* count) { ++*static_cast<int*>(count); });
  }

  int calls_ = 0;
  int closed_ = 0;
  std::stop_source stop_;
  std::shared_ptr<std::function<void()>> during_ = std::make_shared<std::function<void()>>();
  std::shared_ptr<AbandonableCall<OwnedProcess>> call_ =
      std::make_shared<AbandonableCall<OwnedProcess>>(
          [this, during = during_] { return Open(*during); }, stop_.get_token());
};

TEST_F(AbandonableCallTest, TheAnswerReachesTheWaitingTask) {
  EXPECT_TRUE(held());
  call().Run();
  EXPECT_FALSE(held()) << "released before the answer";
  EXPECT_EQ(Wait(), 0U);
  EXPECT_EQ(closed(), 1) << "the task owned the process";
}

TEST_F(AbandonableCallTest, AThrowIsTheAnswerAndGoesOn) {
  During([] { throw std::runtime_error("mock call"); });
  EXPECT_THROW(call().Run(), std::runtime_error) << "for the task wrapper to log";
  EXPECT_EQ(Wait(), kErrorInternal);
}

// The task stops while the call is blocked: it ends at once, and a process that arrives later
// closes with the call.
TEST_F(AbandonableCallTest, AnAnswerAfterTheTaskGaveUpIsDestroyed) {
  std::uint32_t waited = 0;
  During([this, &waited] {
    Stop();
    waited = Wait();
  });
  call().Run();
  EXPECT_EQ(waited, kErrorCancelled);
  EXPECT_EQ(closed(), 0);
  ReleaseCall();
  EXPECT_EQ(closed(), 1);
}

// The stop comes before the call's thread runs, whichever side reads it first.
TEST_F(AbandonableCallTest, AStopBeforeTheThreadRunsMakesNoCall) {
  Stop();
  call().Run();
  EXPECT_EQ(calls(), 0);
  EXPECT_EQ(Wait(), kErrorCancelled);
}

}  // namespace
}  // namespace qi::services::detail
