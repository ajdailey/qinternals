// A capture's start while it reads the open keys: the sessions deliver, and the rows wait.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "fake_capture_backend.h"
#include "qi/capture/capture.h"
#include "qi/capture/event_store.h"
#include "qi/common/expected.h"
#include "qi/native/performance_clock.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

using test::FakeBackend;
using test::SnapshotGate;
using test::StopResult;

constexpr std::chrono::seconds kEffect{30};  // Only a defect reaches it.

[[nodiscard]] bool Eventually(const std::function<bool()>& holds) {
  const auto deadline = std::chrono::steady_clock::now() + kEffect;
  while (!holds()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::yield();
  }
  return true;
}

class CaptureOpenKeysTest : public test::CaptureFixture {
 public:
  [[nodiscard]] std::unique_ptr<Capture> Make(std::unique_ptr<FakeBackend> backend) {
    constexpr std::int64_t kMilliseconds = 1000;
    const auto now = std::make_shared<std::atomic<std::int64_t>>(10'000);
    return std::make_unique<Capture>(workers_, log_, std::move(backend),
                                     CaptureEnvironment{.clock =
                                                            [now] {
                                                              return native::PerformanceClock{
                                                                  .frequency = kMilliseconds,
                                                                  .counter = now->load(),
                                                                  .system_time = 1};
                                                            },
                                                        .now = [now] { return now->load(); },
                                                        .read_command_line = {}});
  }
  // Starts `capture` on a worker; the result comes in `started`.
  void StartOnAWorker(Capture& capture, const std::shared_ptr<StopResult>& started) {
    static_cast<void>(workers_.Submit(
        workers::Pool::kIo, L"capture start", [&capture, started](const std::stop_token& stop) {
          started->Set(capture.Start(test::SmallOptions(), StoreLimits{}, stop).has_value());
        }));
  }
};

TEST_F(CaptureOpenKeysTest, TheKeysAreReadOnceTheProvidersAreEnabled) {
  const std::unique_ptr<Capture> capture = Make(Backend());
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  const std::vector<std::wstring> calls = calls_->Taken();
  const auto read = std::ranges::find(calls, L"open keys");
  ASSERT_NE(read, calls.end());
  EXPECT_LT(std::ranges::find(calls, L"enable capture"), read);
  EXPECT_TRUE(capture->Stop());
}

TEST_F(CaptureOpenKeysTest, AStopDuringTheReadCancelsTheStart) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->keys_wait_for_stop = true;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  const auto started = std::make_shared<StopResult>();
  StartOnAWorker(*capture, started);
  ASSERT_TRUE(calls_->Came(L"open keys"));
  EXPECT_EQ(capture->phase(), CapturePhase::kStarting);
  static_cast<void>(capture->Stop());
  EXPECT_EQ(started->Wait(), std::optional<bool>(false));
  EXPECT_EQ(capture->phase(), CapturePhase::kStopped);
  EXPECT_EQ(test::CountOf(calls_->Taken(), L"stop capture"), 1U);
  EXPECT_EQ(test::ConsumerThreadsAfter(), std::vector<std::wstring>{});
  EXPECT_EQ(log_.Count(L"WARN"), 0U);
}

TEST_F(CaptureOpenKeysTest, AClearDuringTheReadIsDoneAndTheStartGoesOn) {
  std::unique_ptr<FakeBackend> backend = Backend();
  const auto gate = std::make_shared<SnapshotGate>();
  backend->key_gate = gate;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  const auto started = std::make_shared<StopResult>();
  StartOnAWorker(*capture, started);
  ASSERT_TRUE(gate->Entered(1));
  const std::uint64_t generation = capture->view()->generation;
  capture->Clear();
  EXPECT_TRUE(Eventually([&] {
    return !capture->view()->clearing && capture->view()->generation == generation + 1;
  })) << "without waiting for the read";
  gate->Release();
  EXPECT_EQ(started->Wait(), std::optional<bool>(true));
  EXPECT_EQ(capture->phase(), CapturePhase::kRunning);
  EXPECT_TRUE(capture->Stop());
}

TEST_F(CaptureOpenKeysTest, AReadThatFailsIsOneWarnAndTheCaptureRuns) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->keys_fail = true;
  const std::unique_ptr<Capture> capture = Make(std::move(backend));
  ASSERT_TRUE(capture->Start(test::SmallOptions(), StoreLimits{}, {}).has_value());
  EXPECT_EQ(capture->phase(), CapturePhase::kRunning);
  EXPECT_TRUE(capture->Stop());
  EXPECT_EQ(log_.Count(L"WARN open registry keys"), 1U);
}

}  // namespace
}  // namespace qi::capture
