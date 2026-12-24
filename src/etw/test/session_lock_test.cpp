// SessionLock: StopAll stops under the lock when it is free; past kStopLockBound it stops by name
// and logs one WARN; the shutdown steps share one bound, and each stops only while its holder
// exists.

#include "qi/etw/session_lock.h"

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <latch>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::etw {
namespace {

// The stops each path made.
struct Stopped {
  int locked = 0;
  int by_name = 0;
};

[[nodiscard]] SessionLock::Stops Counting(Stopped& stopped) {
  return {.locked = [&stopped] { ++stopped.locked; },
          .by_name = [&stopped]() -> Result<void> {
            ++stopped.by_name;
            return {};
          }};
}

TEST(SessionLockTest, AFreeLockStopsUnderIt) {
  test_support::RecordingLogSink log;
  Stopped stopped;
  SessionLock owner(log, L"test", L"mock sessions", Counting(stopped));
  EXPECT_TRUE(owner.TryLock().owns_lock());
  owner.StopAll();
  EXPECT_EQ(stopped.locked, 1);
  EXPECT_EQ(stopped.by_name, 0);
  EXPECT_EQ(log.Count(L"WARN"), 0U);
}

TEST(SessionLockTest, ACallHeldPastTheBoundStopsByNameWithOneWarn) {
  test_support::RecordingLogSink log;
  Stopped stopped;
  SessionLock owner(log, L"test", L"mock sessions", Counting(stopped));
  workers::Workers workers({}, log);
  std::mutex mutex;
  std::condition_variable changed;
  bool holding = false;
  bool release = false;
  static_cast<void>(
      workers.Submit(workers::Pool::kIo, L"session call", [&](const std::stop_token& /*stop*/) {
        const std::unique_lock held = owner.Lock();
        std::unique_lock lock(mutex);
        holding = true;
        changed.notify_all();
        changed.wait(lock, [&release] { return release; });
      }));
  {
    std::unique_lock lock(mutex);
    ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds{5}, [&holding] { return holding; }));
  }
  // Not waiting is the contract; the bound allows for a loaded host.
  constexpr std::chrono::seconds kNoWait{30};
  const auto asked = std::chrono::steady_clock::now();
  EXPECT_FALSE(owner.TryLock().owns_lock()) << "a call holds it";
  EXPECT_LT(std::chrono::steady_clock::now() - asked, kNoWait);
  const auto before = std::chrono::steady_clock::now();
  owner.StopAll();
  EXPECT_GE(std::chrono::steady_clock::now() - before, kStopLockBound);
  {
    const std::scoped_lock lock(mutex);
    release = true;
    changed.notify_all();
  }
  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(stopped.locked, 0);
  EXPECT_EQ(stopped.by_name, 1);
  EXPECT_EQ(log.Count(L"mock sessions: a session call has not returned; stop by name: done"), 1U);
}

// Two locks whose calls never return: the shutdown waits kStopLockBound for both together, so the
// second stop by name follows the first at once.
TEST(SessionLockTest, TheShutdownStepsShareOneBound) {
  test_support::RecordingLogSink log;
  std::vector<std::chrono::steady_clock::time_point> stops;
  const auto stops_at = [&stops]() -> SessionLock::Stops {
    return {.locked = [] { ADD_FAILURE() << "the lock is held"; },
            .by_name = [&stops]() -> Result<void> {
              stops.push_back(std::chrono::steady_clock::now());
              return {};
            }};
  };
  const auto first = std::make_shared<SessionLock>(log, L"test", L"first", stops_at());
  const auto second = std::make_shared<SessionLock>(log, L"test", L"second", stops_at());
  // The calls' own pool, so the join before step 4 does not wait for them.
  workers::Workers callers({}, log);
  std::latch held(2);
  std::latch release(1);
  for (const std::shared_ptr<SessionLock>& owner : {first, second}) {
    static_cast<void>(callers.Submit(workers::Pool::kIo, L"session call",
                                     [&held, &release, owner](const std::stop_token& /*stop*/) {
                                       const std::unique_lock lock = owner->Lock();
                                       held.count_down();
                                       release.wait();
                                     }));
  }
  held.wait();
  workers::Workers workers({}, log);
  first->StopAtShutdown(workers, L"first", first);
  second->StopAtShutdown(workers, L"second", second);
  const auto began = std::chrono::steady_clock::now();
  workers.Shutdown(workers::Trigger::kRunEnd);
  release.count_down();
  callers.Shutdown(workers::Trigger::kRunEnd);
  ASSERT_EQ(stops.size(), 2U);
  EXPECT_GE(stops.front() - began, kStopLockBound);
  EXPECT_LT(stops.back() - stops.front(), kStopLockBound);
}

TEST(SessionLockTest, TheShutdownStepStopsOnlyWhileItsHolderExists) {
  test_support::RecordingLogSink log;
  Stopped kept;
  Stopped dropped;
  struct Holder {
    explicit Holder(LogSink& log, Stopped& stopped)
        : owner(log, L"test", L"mock sessions", Counting(stopped)) {}
    SessionLock owner;
  };
  workers::Workers workers({}, log);
  auto alive = std::make_shared<Holder>(log, kept);
  alive->owner.StopAtShutdown(workers, L"kept", alive);
  auto gone = std::make_shared<Holder>(log, dropped);
  gone->owner.StopAtShutdown(workers, L"dropped", gone);
  gone.reset();
  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(kept.locked, 1);
  EXPECT_EQ(dropped.locked, 0);
}

}  // namespace
}  // namespace qi::etw
