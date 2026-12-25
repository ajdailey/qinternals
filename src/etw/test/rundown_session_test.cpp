// RundownSession over a fake backend: a run that needs no event, the bound of its drain, what ends
// it, and its stop at the shutdown.

#include "qi/etw/rundown_session.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <new>
#include <stop_token>
#include <vector>

#include "fake_rundown_backend.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::etw {
namespace {

using test::BackendState;
using test::FakeRundownBackend;

constexpr std::chrono::milliseconds kShort{20};
constexpr std::chrono::seconds kLong{30};  // Only a defect reaches it.
constexpr std::uint32_t kErrorBadLength = 24;
constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::uint32_t kErrorOutOfMemory = 14;
constexpr std::uint32_t kErrorTimeout = 1460;

class RundownSessionTest : public ::testing::Test {
 public:
  [[nodiscard]] RundownSession Session(std::vector<native::EtwEvent> events, bool needs_event,
                                       std::chrono::milliseconds drain = kLong) {
    return {workers_,
            log_,
            std::make_shared<FakeRundownBackend>(state_, std::move(events)),
            {.what = L"mock rundown",
             .spec = {.kind = L"mock"},
             .attach_bound = kShort,
             .needs_event = needs_event,
             .drain_bound = drain}};
  }
  [[nodiscard]] std::function<void(const native::EtwEvent&)> Counting() {
    return [events = events_](const native::EtwEvent& /*event*/) { events->fetch_add(1); };
  }

  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  std::shared_ptr<BackendState> state_ = std::make_shared<BackendState>();
  std::shared_ptr<std::atomic<int>> events_ = std::make_shared<std::atomic<int>>(0);
};

TEST_F(RundownSessionTest, ARunGetsEveryEventAndTheLossesOfTheStop) {
  state_->lost_at_stop = {.events_lost = 3, .real_time_buffers_lost = 1};
  const Result<RundownSession::End> end = Session({{}, {}}, true).Run(Counting(), {});
  ASSERT_TRUE(end.has_value());
  EXPECT_EQ(events_->load(), 2);
  EXPECT_EQ(end->losses.value_or(native::EtwLosses{}).events_lost, 3U);
  EXPECT_EQ(state_->stops.load(), 1);
}

TEST_F(RundownSessionTest, WithoutAnEventOnlyARunThatNeedsOneFails) {
  EXPECT_TRUE(Session({}, false).Run(Counting(), {}).has_value());
  const Result<RundownSession::End> needed = Session({}, true).Run(Counting(), {});
  ASSERT_FALSE(needed.has_value());
  EXPECT_EQ(needed.error().code(), kErrorTimeout);
  EXPECT_EQ(state_->stops.load(), 2);
}

TEST_F(RundownSessionTest, ADrainPastItsBoundFailsTheRun) {
  state_->outlives_stop = true;
  const Result<RundownSession::End> end = Session({{}}, true, kShort).Run(Counting(), {});
  ASSERT_FALSE(end.has_value());
  EXPECT_EQ(end.error().code(), kErrorTimeout);
  EXPECT_EQ(state_->stops.load(), 1);
}

TEST_F(RundownSessionTest, AStopRequestAndAFailedStartEndTheRun) {
  std::stop_source canceled;
  canceled.request_stop();
  state_->outlives_stop = true;
  const Result<RundownSession::End> stopped =
      Session({{}}, true).Run(Counting(), canceled.get_token());
  ASSERT_FALSE(stopped.has_value());
  EXPECT_EQ(stopped.error().code(), kErrorCancelled);
  EXPECT_EQ(state_->stops.load(), 1);
  state_->start_fails = Error::Win32(kErrorBadLength, L"StartTraceW");
  const Result<RundownSession::End> failed = Session({{}}, true).Run(Counting(), {});
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code(), kErrorBadLength);
  EXPECT_EQ(state_->stops.load(), 1) << "none started";
}

TEST_F(RundownSessionTest, AnExceptionOfTheEventsFailsTheRun) {
  const Result<RundownSession::End> end =
      Session({{}}, true).Run([](const native::EtwEvent&) { throw std::bad_alloc(); }, {});
  ASSERT_FALSE(end.has_value());
  EXPECT_EQ(end.error().code(), kErrorOutOfMemory);
  EXPECT_EQ(state_->stops.load(), 1);
}

}  // namespace
}  // namespace qi::etw
