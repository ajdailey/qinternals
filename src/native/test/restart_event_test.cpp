// RestartEvent on this thread and another: set, timed out, stopped, the other process ended, and
// the names SignalRestart refuses.

#include "qi/native/restart_event.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <chrono>
#include <stop_token>
#include <string>

#include "qi/native/elevation.h"
#include "qi/test_support/handle_count_guard.h"

namespace qi::native {
namespace {

constexpr std::chrono::milliseconds kLong{30000};
constexpr std::chrono::milliseconds kShort{60};

TEST(RestartEventTest, WaitEndsForEachReason) {
  const Result<RestartEvent> event = RestartEvent::Create();
  ASSERT_TRUE(event) << event.error().ToString();
  EXPECT_EQ(event->Wait(nullptr, kShort, {}), RestartOutcome::kTimedOut);
  std::stop_source stop;
  stop.request_stop();
  EXPECT_EQ(event->Wait(nullptr, kLong, stop.get_token()), RestartOutcome::kStopped);
  // A signaled event stands in for a process that ended.
  const wil::unique_handle ended(CreateEventW(nullptr, TRUE, TRUE, nullptr));
  ASSERT_TRUE(ended);
  EXPECT_EQ(event->Wait(ended.get(), kLong, {}), RestartOutcome::kExited);

  const Result<RestartEvent> other = RestartEvent::Create();
  ASSERT_TRUE(other);
  EXPECT_NE(event->name(), other->name()) << "each event has a name of its own";
}

// Signaled under its name by a token the descriptor admits: an elevated one. A standard user's is
// refused, and the wait goes on.
TEST(RestartEventTest, AnAdministratorSetsItByName) {
  const Result<Elevation> elevation = QueryElevation();
  ASSERT_TRUE(elevation);
  const Result<RestartEvent> event = RestartEvent::Create();
  ASSERT_TRUE(event);
  const Result<void> set = SignalRestart(event->name());
  if (elevation->elevated) {
    EXPECT_TRUE(set) << set.error().ToString();
    EXPECT_EQ(event->Wait(nullptr, kLong, {}), RestartOutcome::kStarted);
  } else {
    ASSERT_FALSE(set);
    EXPECT_EQ(set.error().code(), ERROR_ACCESS_DENIED);
    EXPECT_EQ(event->Wait(nullptr, kShort, {}), RestartOutcome::kTimedOut);
  }
}

TEST(RestartEventTest, AnAbsentOrMalformedNameSetsNothing) {
  std::wstring name;
  {
    const Result<RestartEvent> event = RestartEvent::Create();
    ASSERT_TRUE(event);
    name = event->name();
  }
  const test_support::HandleCountGuard guard;
  const Result<void> closed = SignalRestart(name);
  ASSERT_FALSE(closed);
  EXPECT_EQ(closed.error().code(), ERROR_FILE_NOT_FOUND);
  for (const std::wstring& bad : {std::wstring(), std::wstring(L"x"), LR"(..\)" + name, name + L"0",
                                  std::wstring(32, L'G')}) {
    const Result<void> refused = SignalRestart(bad);
    ASSERT_FALSE(refused) << bad;
    EXPECT_EQ(refused.error().code(), ERROR_INVALID_NAME) << bad;
  }
  EXPECT_EQ(guard.Delta(), 0);
}

}  // namespace
}  // namespace qi::native
