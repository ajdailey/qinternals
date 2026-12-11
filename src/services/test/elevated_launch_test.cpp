// ElevatedLaunch's two sides, each call made on the test's thread: the answer, a launch that
// throws, and a task that gives up during the launch and before it.

#include "elevated_launch.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <utility>

#include "delivery.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/services/launcher.h"
#include "qi/services/operation.h"

namespace qi::services::detail {
namespace {

// Runs the test's `prompt` inside the launch, then gives a process whose close it counts.
class FakeLauncher final : public Launcher {
 public:
  std::function<void()> prompt;
  std::wstring command;  // The last launch's.
  int closed = 0;

  [[nodiscard]] Result<void> Open(const std::wstring& /*target*/) override { return {}; }
  [[nodiscard]] Result<OwnedProcess> RunElevated(const std::wstring& program,
                                                 const std::wstring& arguments) override {
    command = program + L' ' + arguments;
    if (prompt) {
      prompt();
    }
    return OwnedProcess(&closed, [](void* count) { ++*static_cast<int*>(count); });
  }
};

class ElevatedLaunchTest : public ::testing::Test {
 protected:
  [[nodiscard]] FakeLauncher& launcher() { return *launcher_; }
  [[nodiscard]] ElevatedLaunch& launch() { return *launch_; }
  void ReleaseLaunch() { launch_.reset(); }
  // The code of what Wait gave: 0 for a process, which is closed at once.
  [[nodiscard]] std::uint32_t Wait() {
    const Result<OwnedProcess> process = launch_->Wait();
    return process ? 0 : process.error().code();
  }
  // Stops the waiting task.
  void Stop() { stop_.request_stop(); }

 private:
  std::stop_source stop_;
  std::shared_ptr<FakeLauncher> launcher_ = std::make_shared<FakeLauncher>();
  std::shared_ptr<ElevatedLaunch> launch_ =
      std::make_shared<ElevatedLaunch>(launcher_, L"mock.exe", L"-d info", stop_.get_token());
};

TEST_F(ElevatedLaunchTest, TheAnswerReachesTheWaitingTask) {
  launch().Run();
  EXPECT_EQ(launcher().command, L"mock.exe -d info");
  EXPECT_EQ(Wait(), 0U);
  EXPECT_EQ(launcher().closed, 1) << "the task owned the process";
}

TEST_F(ElevatedLaunchTest, AThrowIsTheAnswerAndGoesOn) {
  launcher().prompt = [] { throw std::runtime_error("mock launch"); };
  EXPECT_THROW(launch().Run(), std::runtime_error) << "for the task wrapper to log";
  EXPECT_EQ(Wait(), kErrorInternal);
}

// The task stops while the prompt is open: it ends at once, and the process of a prompt accepted
// later closes with the launch.
TEST_F(ElevatedLaunchTest, AProcessAfterTheTaskGaveUpIsClosed) {
  std::uint32_t waited = 0;
  launcher().prompt = [this, &waited] {
    Stop();
    waited = Wait();
  };
  launch().Run();
  EXPECT_EQ(waited, kErrorCancelled);
  EXPECT_EQ(launcher().closed, 0);
  ReleaseLaunch();
  EXPECT_EQ(launcher().closed, 1);
}

// The stop comes before the launch's thread runs, whichever side reads it first.
TEST_F(ElevatedLaunchTest, AStopBeforeTheLaunchShowsNoPrompt) {
  Stop();
  launch().Run();
  EXPECT_EQ(launcher().command, L"");
  EXPECT_EQ(Wait(), kErrorCancelled);
}

}  // namespace
}  // namespace qi::services::detail
