// The joins' raise of the threads they wait for, through ThreadRegistry and Workers.

#include "thread_registry.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <stop_token>
#include <thread>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::workers::detail {
namespace {

using std::chrono::steady_clock;
using test_support::RecordingLogSink;

constexpr std::chrono::seconds kBound{30};
constexpr std::uint32_t kErrorAccessDenied = 5;

// A registry whose raises are counted, with one thread that runs until it was raised `ends_at`
// times or the test releases it.
class ThreadRegistryTest : public ::testing::Test {
 public:
  void SetUp() override {
    registry_ = std::make_shared<ThreadRegistry>(
        std::shared_ptr<LogSink>(std::shared_ptr<LogSink>(), &log_), nullptr,
        [this](native::ThreadHandle thread) -> Result<void> {
          ++raises_;
          raised_ids_.push_back(native::ThreadIdOf(thread));
          if (fails_) {
            return std::unexpected(Error::Win32(kErrorAccessDenied, L"mock raise"));
          }
          return {};
        });
  }
  void TearDown() override {
    release_ = true;
    EXPECT_TRUE(registry_->JoinUntil(steady_clock::now() + kBound).empty());
    EXPECT_TRUE(
        registry_->JoinUntil(steady_clock::now() + kBound, JoinGroup::kUntilRelease).empty());
  }

  ThreadEntry* StartThread(int ends_at, JoinGroup group = JoinGroup::kStep3) {
    return registry_->Start(
        L"qi-held",
        [this, ends_at](const ThreadEntry& /*self*/, const std::stop_token& /*stop*/) {
          while (!release_.load() && raises_.load() < ends_at) {
            std::this_thread::yield();
          }
        },
        group);
  }

  static constexpr int kNever = 1'000'000;

  RecordingLogSink log_;
  std::shared_ptr<ThreadRegistry> registry_;
  std::atomic<int> raises_{0};
  std::atomic<bool> release_{false};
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
  EXPECT_GE(raises_.load(), kRaises);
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
  EXPECT_EQ(raises_.load(), 1);
  ASSERT_NE(StartThread(kNever, JoinGroup::kAbandonable), nullptr);
  EXPECT_EQ(registry_->JoinUntil(steady_clock::now(), JoinGroup::kAbandonable).size(), 1U);
  EXPECT_EQ(raises_.load(), 1);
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
