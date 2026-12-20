// GuiThreadCalibrationTest: a Workers I/O thread that is not a GUI thread calls PostMessageW once
// to a message-only window, and becomes a GUI thread with USER +1 and GDI 0.
// BecameGuiThreadsAccountFor, which CountsGuard::ExpectFlat applies, excuses USER +1 per thread
// that became a GUI thread or started as one on this measurement.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <format>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>

#include "gdi_settle.h"
#include "gui_fixture.h"
#include "qi/test_support/gdi_user_count_guard.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::ui::test {
namespace {

// Whether GuiThreads lists `id`; nullopt when the list failed.
[[nodiscard]] std::optional<bool> IsGuiThread(std::uint32_t id) {
  const GuiThreadList threads = GuiThreads();
  if (!threads) {
    return std::nullopt;
  }
  return std::ranges::contains(*threads, id, &GuiThreadRecord::id);
}

// The posting task's steps, under `mutex`.
struct Steps {
  std::mutex mutex;
  std::condition_variable_any changed;
  std::uint32_t worker = 0;    // The task's thread, once it runs.
  bool post = false;           // Set by the test once the counts are read.
  std::optional<bool> posted;  // PostMessageW's result.
};

TEST(GuiThreadCalibrationTest, AWorkerThreadsFirstPostMessageAddsOneUserObject) {
  test_support::RecordingLogSink log;
  workers::Workers workers({.io_threads = 1}, log);
  const wil::unique_hwnd target(
      CreateWindowExW(0, L"Message", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr));
  ASSERT_TRUE(target) << "CreateWindowExW: " << GetLastError();
  Steps steps;
  const auto shutdown =
      wil::scope_exit([&workers] { workers.Shutdown(workers::Trigger::kRunEnd); });
  const HWND window = target.get();
  // No user32 call before PostMessageW, so the thread is not a GUI thread until it posts.
  static_cast<void>(workers.Submit(
      workers::Pool::kIo, L"calibration post", [&steps, window](const std::stop_token& stop) {
        std::unique_lock lock(steps.mutex);
        steps.worker = GetCurrentThreadId();
        if (!steps.changed.wait(lock, stop, [&steps] { return steps.post; })) {
          return;
        }
        steps.posted = PostMessageW(window, WM_NULL, 0, 0) != FALSE;
      }));
  const auto worker = [&steps] {
    const std::scoped_lock lock(steps.mutex);
    return steps.worker;
  };
  ASSERT_TRUE(Pump([&worker] { return worker() != 0; })) << "the task did not run";
  const std::uint32_t id = worker();
  const std::optional<bool> gui_before = IsGuiThread(id);
  ASSERT_TRUE(gui_before.has_value() && !*gui_before) << "worker " << id << " was a GUI thread";
  const GuiThreadList threads = GuiThreads();
  const test_support::GdiUserCountGuard counts;
  {
    const std::scoped_lock lock(steps.mutex);
    steps.post = true;
  }
  steps.changed.notify_all();
  ASSERT_TRUE(Pump([&steps] {
    const std::scoped_lock lock(steps.mutex);
    return steps.posted.has_value();
  })) << "the task did not post";
  const std::optional<std::int64_t> user = counts.UserDelta();
  const std::optional<std::int64_t> gdi = counts.GdiDelta();
  const std::optional<bool> gui_after = IsGuiThread(id);
  const std::wstring text = std::format(L"{} | {}", CountState(counts),
                                        test_support::EndedThreadsText(EndedGuiThreads(threads)));
  EXPECT_TRUE(steps.posted.value_or(false)) << "PostMessageW: " << GetLastError();
  EXPECT_EQ(user, std::optional<std::int64_t>(1)) << text;
  EXPECT_EQ(gdi, std::optional<std::int64_t>(0)) << text;
  EXPECT_TRUE(gui_after.value_or(false)) << "worker " << id << " is not a GUI thread";
}

}  // namespace
}  // namespace qi::ui::test
