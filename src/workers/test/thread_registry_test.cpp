// The joins' raise of the threads they wait for, through ThreadRegistry and Workers.

#include "thread_registry.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <stop_token>
#include <thread>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/threads.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"
#include "test_util.h"

namespace qi::workers::detail {
namespace {

using std::chrono::steady_clock;
using test_support::RecordingLogSink;

constexpr std::chrono::seconds kBound{30};
constexpr std::uint32_t kErrorAccessDenied = 5;

// What a held thread reads; its own reference, since a detached one can outlive the test's.
struct Hold {
  std::atomic<int> raises{0};
  std::atomic<bool> release{false};
};

// A registry whose raises are counted, with threads that run until they were raised `ends_at`
// times or the test releases them.
class ThreadRegistryTest : public ::testing::Test {
 public:
  void SetUp() override {
    registry_ = std::make_shared<ThreadRegistry>(
        std::shared_ptr<LogSink>(std::shared_ptr<LogSink>(), &log_),
        [this] {
          if (before_start_) {
            before_start_();
          }
        },
        [this](native::ThreadHandle thread) -> Result<void> {
          ++hold_->raises;
          raised_ids_.push_back(native::ThreadIdOf(thread));
          if (fails_) {
            return std::unexpected(Error::Win32(kErrorAccessDenied, L"mock raise"));
          }
          return {};
        });
  }
  void TearDown() override {
    hold_->release = true;
    EXPECT_TRUE(registry_->JoinUntil(steady_clock::now() + kBound).empty());
    EXPECT_TRUE(
        registry_->JoinUntil(steady_clock::now() + kBound, JoinGroup::kUntilRelease).empty());
    // A detached thread uses the registry and log_ until it has ended.
    EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  }

  ThreadEntry* StartThread(int ends_at, JoinGroup group = JoinGroup::kStep3) {
    return registry_->Start(
        L"qi-held",
        [hold = hold_, ends_at](const ThreadEntry& /*self*/, const std::stop_token& /*stop*/) {
          while (!hold->release.load() && hold->raises.load() < ends_at) {
            std::this_thread::yield();
          }
        },
        group);
  }

  static constexpr int kNever = 1'000'000;

  RecordingLogSink log_;
  std::shared_ptr<ThreadRegistry> registry_;
  std::shared_ptr<Hold> hold_ = std::make_shared<Hold>();
  std::function<void()> before_start_;     // Runs under the registry's lock.
  std::vector<std::uint32_t> raised_ids_;  // The joining thread's.
  bool fails_ = false;
};

TEST_F(ThreadRegistryTest, AJoinRaisesAThreadBeforeItWaits) {
  const ThreadEntry* entry = StartThread(kNever);
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(registry_->JoinUntil(steady_clock::now()).size(), 1U) << "no time to wait";
  EXPECT_EQ(raised_ids_, std::vector<std::uint32_t>{entry->id});
}

// The thread that entered background mode after a raise.
TEST_F(ThreadRegistryTest, AJoinRaisesAThreadStillRunningAgain) {
  constexpr int kRaises = 3;
  ASSERT_NE(StartThread(kRaises), nullptr);
  EXPECT_TRUE(registry_->JoinUntil(steady_clock::now() + kBound).empty());
  EXPECT_GE(hold_->raises.load(), kRaises);
}

TEST_F(ThreadRegistryTest, ARaiseThatFailsIsOneDebugLineAndTheJoinGoesOn) {
  constexpr int kRaises = 3;
  fails_ = true;
  ASSERT_NE(StartThread(kRaises), nullptr);
  EXPECT_TRUE(registry_->JoinUntil(steady_clock::now() + kBound).empty());
  EXPECT_EQ(log_.Count(L"DEBUG qi-held: "), 1U);
}

TEST_F(ThreadRegistryTest, OnlyTheAbandonableThreadsAreNotRaised) {
  ASSERT_NE(StartThread(kNever, JoinGroup::kUntilRelease), nullptr);
  EXPECT_EQ(registry_->JoinUntil(steady_clock::now(), JoinGroup::kUntilRelease).size(), 1U);
  EXPECT_EQ(hold_->raises.load(), 1);
  ASSERT_NE(StartThread(kNever, JoinGroup::kAbandonable), nullptr);
  EXPECT_EQ(registry_->JoinUntil(steady_clock::now(), JoinGroup::kAbandonable).size(), 1U);
  EXPECT_EQ(hold_->raises.load(), 1);
}

// The lock's holder can be the thread that needs the raise.
TEST_F(ThreadRegistryTest, AJoinRaisesItsThreadsWhileAnotherThreadHoldsTheLock) {
  ASSERT_NE(StartThread(kNever), nullptr);
  bool raised_meanwhile = false;
  before_start_ = [this, &raised_meanwhile] {
    const int seen = hold_->raises.load();
    raised_meanwhile =
        test_util::WaitUntil([this, seen] { return hold_->raises.load() > seen; }, kBound);
  };
  std::jthread starter([this] {
    EXPECT_TRUE(test_util::WaitUntil([this] { return hold_->raises.load() > 0; }, kBound));
    EXPECT_NE(registry_->Start(L"qi-late", [](const ThreadEntry&, const std::stop_token&) {}),
              nullptr);
    hold_->release = true;
  });
  EXPECT_TRUE(registry_->JoinUntil(steady_clock::now() + kBound).empty());
  starter.join();
  EXPECT_TRUE(raised_meanwhile);
}

// The shutdown's order: a task raised before the stop would go on working.
TEST(ShutdownPriorityTest, TheTasksTokenIsStoppedAtTheFirstRaise) {
  RecordingLogSink log;
  std::stop_token token;
  std::atomic<bool> raised{false};
  std::vector<bool> stopped;
  Workers workers({.raise_priority = [&](native::ThreadHandle /*thread*/) -> Result<void> {
                    stopped.push_back(token.stop_requested());
                    raised = true;
                    return {};
                  }},
                  log);
  std::atomic<bool> runs{false};
  static_cast<void>(workers.Submit(
      workers::Pool::kIo, L"lazy",
      [&](const std::stop_token& stop) {
        token = stop;
        runs = true;
        while (!raised.load()) {
          std::this_thread::yield();
        }
      },
      Priority::kLazy));
  while (!runs.load()) {
    std::this_thread::yield();
  }
  workers.Shutdown(Trigger::kRunEnd);
  ASSERT_FALSE(stopped.empty());
  EXPECT_TRUE(stopped.front());
}

}  // namespace
}  // namespace qi::workers::detail
