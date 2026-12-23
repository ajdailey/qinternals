// CaptureService: the updates and where they end, a stop that fails, a capture that ends by itself,
// and the shutdown; each with one completion and the busy count back at 0.

#include "qi/services/capture_service.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <new>
#include <utility>

#include "capture_service_fixture.h"
#include "fake_capture_backend.h"
#include "qi/common/error.h"
#include "qi/services/busy.h"
#include "qi/workers/shutdown.h"

namespace qi::services {
namespace {

using capture::test::FakeBackend;

class CaptureServiceTest : public test::CaptureServiceFixture {};

TEST_F(CaptureServiceTest, UpdatesRunFromTheStartToTheStopsResultAndNotPastIt) {
  Make(Backend());
  EXPECT_EQ(service_->Current(), CaptureUpdate{});
  static_cast<void>(Start());
  EXPECT_EQ(counts_->busy(), 1U);
  ASSERT_TRUE(Done(started_));
  EXPECT_EQ(started_->generation, 1U);
  ASSERT_TRUE(started_->result.has_value());
  EXPECT_EQ(started_->result->status, CaptureStatus::kRunning);
  EXPECT_EQ(counts_->busy(), 0U);
  ASSERT_TRUE(Until([this] {
    return !updates_.empty() && updates_.back().second.elapsed > std::chrono::milliseconds(0);
  }));
  EXPECT_EQ(updates_.back().first, 1U) << "the start's generation";

  Stop();
  EXPECT_EQ(counts_->busy(), 1U);
  ASSERT_TRUE(Done(stopped_));
  EXPECT_EQ(stopped_->generation, 2U);
  ASSERT_TRUE(stopped_->result.has_value());
  EXPECT_EQ(stopped_->result->status, CaptureStatus::kStopped);
  EXPECT_TRUE(stopped_->result->complete);
  const std::size_t seen = updates_.size();
  ASSERT_TRUE(TwoMorePeriods());
  EXPECT_EQ(updates_.size(), seen);
  EXPECT_EQ(service_->Current(), *stopped_->result) << "the elapsed time stands";
  EXPECT_EQ(started_->calls, 1);
  EXPECT_EQ(stopped_->calls, 1);
}

// The first stop fails before it changes anything.
TEST_F(CaptureServiceTest, AStopThatFailsLeavesTheUpdatesOfTheRunningCapture) {
  const auto failures = std::make_shared<std::atomic<int>>(1);
  Make(Backend(), {}, {.stop = [failures] {
         if (failures->fetch_sub(1) > 0) {
           throw std::bad_alloc();
         }
         return std::chrono::steady_clock::now();
       }});
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  Stop();
  ASSERT_TRUE(Done(stopped_));
  EXPECT_FALSE(stopped_->result.has_value());
  EXPECT_EQ(service_->Current().status, CaptureStatus::kRunning);
  const std::chrono::milliseconds elapsed = service_->Current().elapsed;
  updates_.clear();
  EXPECT_TRUE(Until(
      [this, elapsed] { return !updates_.empty() && updates_.back().second.elapsed > elapsed; }));
  Stop();
  ASSERT_TRUE(Done(stopped_));
  ASSERT_TRUE(stopped_->result.has_value());
  EXPECT_EQ(stopped_->result->status, CaptureStatus::kStopped);
}

TEST_F(CaptureServiceTest, ACaptureThatEndsByItselfIsAnUpdateAndItsStopIsNotBusy) {
  std::unique_ptr<FakeBackend> backend = Backend();
  const auto source = backend->manifest_source;
  Make(std::move(backend));
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  source->End(Error::Win32(capture::test::kErrorBadLength, L"ProcessTrace"));
  ASSERT_TRUE(Until([this] {
    return !updates_.empty() && updates_.back().second.status == CaptureStatus::kEnded;
  }));
  EXPECT_NE(updates_.back().second.reason, L"");
  Stop(Busy::kContinuous);
  EXPECT_EQ(counts_->busy(), 0U);
  ASSERT_TRUE(Done(stopped_));
  ASSERT_TRUE(stopped_->result.has_value());
  EXPECT_FALSE(stopped_->result->complete);
  EXPECT_EQ(stopped_->result->status, CaptureStatus::kStopped);
}

// Closing the program: step 1 closes the dispatcher, so nothing completes, and nothing is busy.
TEST_F(CaptureServiceTest, AShutdownWhileRunningEndsTheCapture) {
  Make(Backend());
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  dispatcher_.Close();
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_EQ(service_->Current().status, CaptureStatus::kStopped);
  EXPECT_FALSE(service_->Current().complete);
}

}  // namespace
}  // namespace qi::services
