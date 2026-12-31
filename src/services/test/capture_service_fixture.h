#pragma once

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "capture_parts.h"
#include "fake_capture_backend.h"
#include "qi/capture/capture.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/performance_clock.h"
#include "qi/native/replacing_file.h"
#include "qi/services/busy.h"
#include "qi/services/capture_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"

namespace qi::services::test {

// A generous bound for an effect of another thread; only a defect reaches it.
inline constexpr std::chrono::seconds kEffect{30};
inline constexpr std::chrono::milliseconds kPoll{20};
inline constexpr std::uint32_t kErrorNoResult = 1;
inline constexpr std::int64_t kNow = 10'000;

// What one operation delivered.
template <typename T>
struct Outcome {
  int calls = 0;
  std::uint64_t generation = 0;
  Result<T> result = std::unexpected(Error::Win32(kErrorNoResult, L"no result yet"));
};

// The clocks, the hooks and the options a test sets; a clock left empty stands, or is the system's.
struct Clocks {
  std::function<std::int64_t()> now{};
  std::function<std::chrono::steady_clock::time_point()> stop{};
  std::function<void()> after_threads_start{};
  std::function<std::uint32_t(native::ReplacingStep)> file_step{};
  std::function<native::VolumeSpace()> file_space{};
  capture::CaptureOptions options = capture::test::SmallOptions();
};

// A CaptureService over a fake backend on Workers and a ManualDispatcher.
class CaptureServiceFixture : public capture::test::CaptureFixture {
 public:
  void TearDown() override {
    EXPECT_EQ(counts_->busy(), 0U);
    EXPECT_EQ(counts_->background(), 0U);
    capture::test::CaptureFixture::TearDown();
  }

  void Make(std::unique_ptr<capture::test::FakeBackend> backend,
            std::function<std::wstring(std::wstring_view)> path_text = {}, Clocks clocks = {}) {
    service_ = detail::MakeCaptureService(
        {.workers = &workers_, .dispatcher = &dispatcher_, .log = &log_},
        {.backend = std::move(backend),
         .environment = {.clock =
                             [] {
                               constexpr std::int64_t kMilliseconds = 1000;
                               constexpr std::uint64_t kSystemTime = 134'424'072'000'000'000;
                               return native::PerformanceClock{.frequency = kMilliseconds,
                                                               .counter = kNow,
                                                               .system_time = kSystemTime};
                             },
                         .now = clocks.now ? std::move(clocks.now)
                                           : std::function<std::int64_t()>([] { return kNow; }),
                         .read_command_line = {},
                         .stop_clock =
                             clocks.stop ? std::move(clocks.stop) : &std::chrono::steady_clock::now,
                         .after_threads_start = std::move(clocks.after_threads_start)},
         .options = clocks.options,
         .path_text = std::move(path_text),
         .before_file_step = std::move(clocks.file_step),
         .file_space = std::move(clocks.file_space)});
  }
  [[nodiscard]] BusyGuard Enter(Busy busy) { return ActivityCounts::Enter(counts_, 0, busy); }
  template <typename T>
  [[nodiscard]] static Completion<T> Into(const std::shared_ptr<Outcome<T>>& outcome) {
    return [outcome](std::uint64_t generation, Result<T> result) {
      ++outcome->calls;
      outcome->generation = generation;
      outcome->result = std::move(result);
    };
  }

  Ticket Start(CaptureStart start = {}) {
    started_ = std::make_shared<Outcome<CaptureUpdate>>();
    return service_->Start(
        std::move(start), ++generation_, Enter(Busy::kBusy),
        [this](std::uint64_t generation, const CaptureUpdate& update) {
          updates_.emplace_back(generation, update);
        },
        Into(started_));
  }
  void Stop(Busy busy = Busy::kBusy) {
    stopped_ = std::make_shared<Outcome<CaptureUpdate>>();
    service_->Stop(++generation_, Enter(busy), Into(stopped_));
  }
  // Drains the dispatcher until `holds`, or the bound passes.
  [[nodiscard]] bool Until(const std::function<bool()>& holds) {
    const auto deadline = std::chrono::steady_clock::now() + kEffect;
    while (!holds()) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      static_cast<void>(dispatcher_.WaitForPost(kPoll));
      static_cast<void>(dispatcher_.Drain());
    }
    return true;
  }
  template <typename T>
  [[nodiscard]] bool Done(const std::shared_ptr<Outcome<T>>& outcome) {
    return Until([&outcome] { return outcome->calls > 0; });
  }
  // Drains the dispatcher until a timer like the updates' own, started now, ran twice.
  [[nodiscard]] bool TwoMorePeriods() {
    const auto ran = std::make_shared<std::atomic<int>>(0);
    const workers::TimerHandle marker =
        workers_.Every(capture::kViewPeriod, workers::Pool::kCpu, L"marker",
                       [ran](const std::stop_token& /*stop*/) { ++*ran; });
    const bool twice = Until([&ran] { return ran->load() >= 2; });
    marker.Cancel();
    return twice;
  }
  [[nodiscard]] static std::ptrdiff_t FilesIn(const test_support::ScopedTempDir& folder) {
    return std::distance(std::filesystem::directory_iterator(folder.path()), {});
  }

  test_support::ManualDispatcher dispatcher_;
  std::shared_ptr<ActivityCounts> counts_ = std::make_shared<ActivityCounts>(1);
  std::unique_ptr<CaptureService> service_;
  std::uint64_t generation_ = 0;
  std::vector<std::pair<std::uint64_t, CaptureUpdate>> updates_;
  std::shared_ptr<Outcome<CaptureUpdate>> started_;
  std::shared_ptr<Outcome<CaptureUpdate>> stopped_;
};

}  // namespace qi::services::test
