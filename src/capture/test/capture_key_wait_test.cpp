// How long the rows wait for the names of the open keys, and what ends the wait: a newer event, the
// clock or a stop.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "capture_open_keys_rig.h"
#include "fake_capture_backend.h"
#include "qi/capture/capture.h"
#include "qi/capture/event_store.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

using test::CaptureOpenKeysTest;
using test::Eventually;
using test::FakeBackend;
using test::kBacklogEvents;
using test::KeyEvent;
using test::kKeyName;
using test::kRead;
using test::kWindowMs;
using test::Named;
using test::StopResult;
using test::Unnamed;

// The key at the address was closed and another opened there before the read. Both events are still
// to come when the window has passed.
TEST_F(CaptureOpenKeysTest, ConsumersBehindTheWindowGiveNoRowTheNextKeysName) {
  constexpr std::int64_t kBehind = 3000;
  const std::unique_ptr<Capture> capture = Make(KeyBackend());
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  now_->store(kRead + kBehind);
  LetTheMergeTurn();
  EXPECT_EQ(capture->view()->events, 0U);
  Deliver(Backlog());
  EXPECT_TRUE(capture->Stop());
  const std::vector<std::wstring> paths = Paths(*capture);
  ASSERT_EQ(paths.size(), 5U);
  EXPECT_EQ(paths.at(0), L"") << "of the key closed";
  EXPECT_EQ(paths.at(3), kKeyName);
}

// The same backlog after the bound of the wait: it is late, and the read's own events have no row
// then either.
TEST_F(CaptureOpenKeysTest, ConsumersBehindTheBoundNameNothingAndShowNoneOfTheReadsOwn) {
  const std::unique_ptr<Capture> capture = Make(KeyBackend());
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  Deliver({{.time = kRead + 1}});
  now_->store(kRead + (3 * kWindowMs));
  EXPECT_EQ(Paths(*capture, 2), std::vector<std::wstring>(2));
  Deliver(Backlog());
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(Paths(*capture), std::vector<std::wstring>(6));
  EXPECT_EQ(capture->view()->merge.late, 5U);
}

// Nothing tells that a close from before the read is not still to come.
TEST_F(CaptureOpenKeysTest, WithoutANewerEventTheWaitEndsWithoutNames) {
  constexpr std::int64_t kBoundMs = 3 * kWindowMs;
  const std::unique_ptr<Capture> capture = Make(KeyBackend());
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  now_->store(kRead + kBoundMs - 1);
  LetTheMergeTurn();
  EXPECT_EQ(capture->view()->events, 0U);
  now_->store(kRead + kBoundMs);
  EXPECT_EQ(Paths(*capture), Unnamed());
  EXPECT_EQ(log_.Count(L"INFO open registry keys: none named, no event from 2 s after the read"),
            1U);
  EXPECT_TRUE(capture->Stop());
}

TEST_F(CaptureOpenKeysTest, AStopThatDrainedNeedsNoNewerEvent) {
  const std::unique_ptr<Capture> capture = Make(KeyBackend());
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  now_->store(kRead + kWindowMs);
  LetTheMergeTurn();
  EXPECT_EQ(capture->view()->events, 0U);
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(Paths(*capture), Named());
}

// The consumers can drain for seconds: the rows do not wait for the end of it, nor for a newer
// event, which does not come.
TEST_F(CaptureOpenKeysTest, AStopThatDrainsStoresTheRowsOnceTheWindowPassed) {
  std::unique_ptr<FakeBackend> backend = WithKey(OutlivingBackend());
  const std::vector<std::shared_ptr<test::FakeSource>> sources{backend->manifest_source,
                                                               backend->kernel_source};
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  CaptureOptions options = test::SmallOptions();
  options.stop_bound = test::kHeld;
  ASSERT_TRUE(capture->Start(options, StoreLimits{}, {}).has_value());
  const auto stopped = std::make_shared<StopResult>();
  static_cast<void>(workers_.Submit(
      workers::Pool::kIo, L"capture stop",
      [&capture, stopped](const std::stop_token& /*stop*/) { stopped->Set(capture->Stop()); }));
  ASSERT_TRUE(calls_->Came(L"stop kernel"));
  LetTheMergeTurn();
  now_->store(kRead + kWindowMs);
  EXPECT_EQ(Paths(*capture), Unnamed());
  EXPECT_EQ(capture->phase(), CapturePhase::kStopping);
  for (const std::shared_ptr<test::FakeSource>& source : sources) {
    source->Drain();
  }
  EXPECT_EQ(stopped->Wait(), std::optional<bool>(true));
}

TEST_F(CaptureOpenKeysTest, TheWaitEndsByTheClockUnderABacklog) {
  const std::unique_ptr<Capture> capture = Make(KeyBackend());
  ASSERT_TRUE(capture->Start({}, StoreLimits{}, {}).has_value());
  EXPECT_FALSE(SettledUnderABacklog(kRead + (3 * kWindowMs) - 1));
  EXPECT_TRUE(SettledUnderABacklog(kRead + (3 * kWindowMs)));
  EXPECT_EQ(log_.Count(L"none named, the events waiting were not all read in time"), 1U);
  // A Stop has a bound for the rows still to store.
  EXPECT_TRUE(Eventually([&] { return capture->view()->events == (2 * kBacklogEvents) + 1; }));
  EXPECT_TRUE(capture->Stop());
}

// The stop begins at the time the clock has then, not at that of the events taken.
TEST_F(CaptureOpenKeysTest, TheWaitInAStopEndsByTheClockUnderABacklog) {
  std::unique_ptr<FakeBackend> backend = WithKey(OutlivingBackend());
  const std::vector<std::shared_ptr<test::FakeSource>> sources{backend->manifest_source,
                                                               backend->kernel_source};
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  CaptureOptions options;
  options.stop_bound = test::kHeld;
  ASSERT_TRUE(capture->Start(options, StoreLimits{}, {}).has_value());
  EXPECT_FALSE(SettledUnderABacklog(kRead + kWindowMs, [&] {
    static_cast<void>(workers_.Submit(
        workers::Pool::kIo, L"capture stop",
        [&capture](const std::stop_token& /*stop*/) { static_cast<void>(capture->Stop()); }));
    ASSERT_TRUE(calls_->Came(L"stop kernel"));
  }));
  EXPECT_TRUE(SettledUnderABacklog(kRead + (2 * kWindowMs)));
  EXPECT_EQ(log_.Count(L"none named, the stop still waited for events"), 1U);
  for (const std::shared_ptr<test::FakeSource>& source : sources) {
    source->Drain();
  }
  EXPECT_TRUE(Eventually([&] { return capture->phase() == CapturePhase::kStopped; }));
}

// The flush thread's query of the losses holds the sessions' lock.
TEST_F(CaptureOpenKeysTest, LossesThatCannotBeReadDoNotHoldTheRows) {
  const auto queried = std::make_shared<std::atomic<bool>>(false);
  const auto release = std::make_shared<std::atomic<bool>>(false);
  std::unique_ptr<FakeBackend> backend = KeyBackend();
  backend->faults.lost_now = [queried, release] {
    queried->store(true);
    EXPECT_TRUE(Eventually([&] { return release->load(); }));
    return 0U;
  };
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  ASSERT_TRUE(Eventually([&] { return queried->load(); }));
  PassTheWindow();
  LetTheMergeTurn();
  EXPECT_EQ(capture->view()->events, 0U);
  now_->store(kRead + (3 * kWindowMs));
  EXPECT_TRUE(Eventually([&] { return capture->view()->events != 0; }));
  EXPECT_EQ(log_.Count(L"none named, the losses could not be read in time"), 1U);
  release->store(true);
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(Paths(*capture).front(), L"");
}

TEST_F(CaptureOpenKeysTest, AGapWithoutALaterEventEndsTheWaitByTheClock) {
  const std::unique_ptr<Capture> capture = Make(KeyBackend());
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  gate_->Hold();
  Deliver(std::vector<KeyEvent>(2 * test::kSmall.records));
  EXPECT_FALSE(gate_->ReleaseAndSeeSettled());
  now_->store(kRead + (3 * kWindowMs));
  EXPECT_TRUE(Eventually([&] { return capture->view()->events != 0; }));
  EXPECT_EQ(log_.Count(L"none named, events were dropped, and none came after them"), 1U);
  EXPECT_TRUE(capture->Stop());
}

// No later record tells of the events dropped: a close of the key can be among them.
TEST_F(CaptureOpenKeysTest, EventsDroppedBeforeTheStopLeaveTheKeysUnnamed) {
  const std::unique_ptr<Capture> capture = Make(KeyBackend());
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  gate_->Hold();
  Deliver(std::vector<KeyEvent>(2 * test::kSmall.records));
  EXPECT_FALSE(gate_->ReleaseAndSeeSettled());
  EXPECT_TRUE(capture->Stop());
  EXPECT_NE(capture->view()->dropped, 0U);
  EXPECT_FALSE(std::ranges::contains(Paths(*capture), kKeyName));
  EXPECT_EQ(log_.Count(L"none named, events were dropped before the stop"), 1U);
}

}  // namespace
}  // namespace qi::capture
