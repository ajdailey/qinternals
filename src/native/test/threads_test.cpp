// Thread helpers, the console event mapping and stack capture. The capture reads the hang
// watchdog's thread, which every test executable runs (qi::test_main), parked in a wait.

#include "qi/native/threads.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "console_events.h"
#include "qi/native/console_control.h"
#include "qi/native/stack_capture.h"
#include "qi/test_support/emulation.h"

namespace qi::native {
namespace {

using std::chrono::milliseconds;

// The name of this process's thread `id`; empty when it is not listed.
[[nodiscard]] std::wstring ThreadName(std::uint32_t id) {
  const Result<std::vector<ThreadEntry>> threads = ListThisProcessThreads();
  if (!threads) {
    ADD_FAILURE() << ::testing::PrintToString(threads.error().ToString());
    return {};
  }
  const auto it = std::ranges::find(*threads, id, &ThreadEntry::id);
  return it == threads->end() ? std::wstring() : it->name;
}

TEST(ThreadsTest, NamesTheCallingThread) {
  ASSERT_TRUE(NameCurrentThread(L"native-test-name").has_value());
  EXPECT_EQ(ThreadName(CurrentThreadId()), L"native-test-name");
  ASSERT_TRUE(NameCurrentThread(L"").has_value());
}

// The main thread starts at the executable's entry point.
TEST(ThreadsTest, ReadsTheStartModule) {
  const std::wstring executable = ExecutableFileName();
  EXPECT_TRUE(executable.ends_with(L".exe")) << ::testing::PrintToString(executable);
  EXPECT_EQ(ThreadStartModule(CurrentThreadId()), executable);
  EXPECT_EQ(ThreadStartModule(0), L"");
}

TEST(ThreadsTest, RaisesAThreadInBackgroundMode) {
  const HANDLE self = GetCurrentThread();
  {
    const BackgroundModeScope background;
    ASSERT_TRUE(background.active());
    EXPECT_LT(GetThreadPriority(self), THREAD_PRIORITY_NORMAL);
    EXPECT_TRUE(RaiseToNormalPriority(self));
    EXPECT_EQ(GetThreadPriority(self), THREAD_PRIORITY_NORMAL);
  }
  EXPECT_EQ(GetThreadPriority(self), THREAD_PRIORITY_NORMAL);
}

TEST(ThreadsTest, RaisingWithNoThreadIsAnError) {
  const Result<void> raised = RaiseToNormalPriority(nullptr);
  ASSERT_FALSE(raised);
  EXPECT_EQ(raised.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_HANDLE));
}

TEST(ThreadsTest, KernelEventWaitsForSetAndReset) {
  const Result<KernelEvent> first = KernelEvent::Create();
  const Result<KernelEvent> second = KernelEvent::Create();
  ASSERT_TRUE(first.has_value() && second.has_value());
  EXPECT_FALSE(first->WaitFor(milliseconds(0)));
  EXPECT_EQ(KernelEvent::WaitForEither(*first, *second, milliseconds(0)), std::nullopt);
  second->Set();
  EXPECT_EQ(KernelEvent::WaitForEither(*first, *second, std::nullopt), std::optional<int>(1));
  first->Set();
  EXPECT_EQ(KernelEvent::WaitForEither(*first, *second, milliseconds(0)), std::optional<int>(0));
  first->Reset();
  EXPECT_FALSE(first->WaitFor(milliseconds(0)));
}

TEST(ThreadsTest, MapsEveryConsoleControlType) {
  EXPECT_EQ(ConsoleEventFromControlType(CTRL_C_EVENT), ConsoleEvent::kCtrlC);
  EXPECT_EQ(ConsoleEventFromControlType(CTRL_BREAK_EVENT), ConsoleEvent::kCtrlBreak);
  EXPECT_EQ(ConsoleEventFromControlType(CTRL_CLOSE_EVENT), ConsoleEvent::kClose);
  EXPECT_EQ(ConsoleEventFromControlType(CTRL_LOGOFF_EVENT), ConsoleEvent::kLogoff);
  EXPECT_EQ(ConsoleEventFromControlType(CTRL_SHUTDOWN_EVENT), ConsoleEvent::kShutdown);
  EXPECT_EQ(ConsoleEventFromControlType(3), std::nullopt);
}

TEST(ThreadsTest, OneConsoleControlHandlerAtATime) {
  {
    const Result<ConsoleControlHandler> first = ConsoleControlHandler::Install([](ConsoleEvent) {});
    ASSERT_TRUE(first.has_value()) << first.error().ToString();
    const Result<ConsoleControlHandler> second =
        ConsoleControlHandler::Install([](ConsoleEvent) {});
    ASSERT_FALSE(second.has_value());
    EXPECT_EQ(second.error().code(), static_cast<std::uint32_t>(ERROR_ALREADY_REGISTERED));
  }
  const Result<ConsoleControlHandler> after = ConsoleControlHandler::Install([](ConsoleEvent) {});
  EXPECT_TRUE(after.has_value());
}

constexpr std::wstring_view kUnavailable =
    L"stack capture unavailable under emulation; use the ARM64 build";

// The watchdog thread waits in a condition variable: its innermost frame is in ntdll and a
// later one in this executable, which links the watchdog. Under emulation the capture
// MakeStackCapture returns reports itself unavailable instead.
TEST(StackCaptureTest, CapturesTheWatchdogThread) {
  const Result<std::vector<ThreadEntry>> threads = ListThisProcessThreads();
  ASSERT_TRUE(threads.has_value());
  const auto watchdog = std::ranges::find(*threads, L"test-hang-watchdog", &ThreadEntry::name);
  ASSERT_NE(watchdog, threads->end());
  const Result<ModuleMap> modules = ModuleMap::OfThisProcess();
  ASSERT_TRUE(modules.has_value()) << modules.error().ToString();
  const std::unique_ptr<StackCapture> capture = MakeStackCapture();
  const Result<std::span<const std::uintptr_t>> frames =
      capture->CaptureById(watchdog->id, *modules);
  if (test_support::RunsEmulated()) {
    ASSERT_FALSE(frames.has_value()) << frames->size() << " frames";
    EXPECT_EQ(frames.error().operation(), kUnavailable);
    return;
  }
  ASSERT_TRUE(frames.has_value()) << frames.error().ToString();
  ASSERT_GE(frames->size(), 2U);
  std::vector<std::wstring> described;
  for (const std::uintptr_t frame : *frames) {
    described.push_back(modules->Describe(frame));
  }
  EXPECT_EQ(described.front().rfind(L"ntdll.dll+0x", 0), 0U) << described.front();
  EXPECT_TRUE(std::ranges::any_of(described, [](const std::wstring& frame) {
    return frame.starts_with(L"qi_native_test.exe+0x");
  })) << ::testing::PrintToString(described);
}

TEST(StackCaptureTest, ChoosesTheImplementationForTheHost) {
  EXPECT_EQ(StackCaptureProbeFailure(), std::nullopt);
  const std::unique_ptr<StackCapture> capture = MakeStackCapture();
  if (test_support::RunsEmulated()) {
    EXPECT_NE(dynamic_cast<UnavailableStackCapture*>(capture.get()), nullptr);
  } else {
    EXPECT_NE(dynamic_cast<StackWalker*>(capture.get()), nullptr);
  }
}

TEST(StackCaptureTest, WalkerRefusesTheCallingThread) {
  const Result<ModuleMap> modules = ModuleMap::OfThisProcess();
  ASSERT_TRUE(modules.has_value());
  StackWalker capture;
  const Result<std::span<const std::uintptr_t>> frames =
      capture.CaptureById(CurrentThreadId(), *modules);
  ASSERT_FALSE(frames.has_value());
  EXPECT_EQ(frames.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_PARAMETER));
}

// Constructed directly, so it runs on every host.
TEST(StackCaptureTest, UnavailableCaptureFailsWithTheEmulationText) {
  const Result<ModuleMap> modules = ModuleMap::OfThisProcess();
  ASSERT_TRUE(modules.has_value());
  UnavailableStackCapture capture;
  const Result<std::span<const std::uintptr_t>> by_id =
      capture.CaptureById(CurrentThreadId(), *modules);
  ASSERT_FALSE(by_id.has_value());
  EXPECT_EQ(by_id.error().code(), static_cast<std::uint32_t>(ERROR_NOT_SUPPORTED));
  EXPECT_EQ(by_id.error().operation(), kUnavailable);
  const Result<std::span<const std::uintptr_t>> by_handle =
      capture.Capture(GetCurrentThread(), *modules);
  ASSERT_FALSE(by_handle.has_value());
  EXPECT_EQ(by_handle.error(), by_id.error());
  EXPECT_EQ(capture.fault(), std::nullopt);
}

TEST(StackCaptureTest, DescribesAnAddressOutsideEveryModule) {
  const Result<ModuleMap> modules = ModuleMap::OfThisProcess();
  ASSERT_TRUE(modules.has_value());
  EXPECT_EQ(modules->Describe(0x10), L"0x10");
}

}  // namespace
}  // namespace qi::native
