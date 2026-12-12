#include "qi/test_main/hang_watchdog.h"

#include <cstdio>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "qi/native/stack_capture.h"
#include "qi/native/threads.h"

namespace qi::test_main {
namespace {

void Print(const std::wstring& text) {
  std::fputws(text.c_str(), stderr);
  std::fflush(stderr);
}

}  // namespace

HangWatchdog::HangWatchdog(std::chrono::seconds limit)
    : limit_(limit), thread_([this](const std::stop_token& stop) { Run(stop); }) {
  named_.acquire();
}

HangWatchdog::~HangWatchdog() {
  thread_.request_stop();
  thread_.join();
}

void HangWatchdog::Arm(std::string name) {
  {
    const std::scoped_lock lock(mutex_);
    test_ = std::move(name);
    deadline_ = std::chrono::steady_clock::now() + limit_;
    ++arms_;
  }
  changed_.notify_all();
}

void HangWatchdog::Disarm() {
  {
    const std::scoped_lock lock(mutex_);
    test_.reset();
    ++arms_;
  }
  changed_.notify_all();
}

void HangWatchdog::Run(const std::stop_token& stop) {
  if (const Result<void> named = native::NameCurrentThread(L"test-hang-watchdog"); !named) {
    Print(std::format(L"hang watchdog: {}\n", named.error().ToString()));
  }
  named_.release();
  std::unique_lock lock(mutex_);
  while (!stop.stop_requested()) {
    if (!test_) {
      changed_.wait(lock, stop, [this] { return test_.has_value(); });
      continue;
    }
    const std::uint64_t armed = arms_;
    if (!changed_.wait_until(lock, stop, deadline_, [this, armed] { return arms_ != armed; }) &&
        !stop.stop_requested()) {
      Expire(*test_);
    }
  }
}

void HangWatchdog::Expire(const std::string& name) const {
  Print(std::format(L"hang watchdog: {} ran past {} s\n", std::wstring(name.begin(), name.end()),
                    limit_.count()));
  const Result<native::ModuleMap> modules = native::ModuleMap::OfThisProcess();
  const Result<std::vector<native::ThreadEntry>> threads = native::ListThisProcessThreads();
  if (!modules || !threads) {
    Print(std::format(L"hang watchdog: no stacks: {}\n",
                      !modules ? modules.error().ToString() : threads.error().ToString()));
    native::TerminateThisProcess(kHangExitCode);
  }
  const std::unique_ptr<native::StackCapture> capture = native::MakeStackCapture();
  const std::uint32_t self = native::CurrentThreadId();
  for (const native::ThreadEntry& thread : *threads) {
    if (thread.id == self) {
      continue;
    }
    std::wstring text = std::format(L"thread {} '{}':\n", thread.id, thread.name);
    const Result<std::span<const std::uintptr_t>> frames =
        capture->CaptureById(thread.id, *modules);
    if (!frames) {
      text.append(std::format(L"  {}\n", frames.error().ToString()));
    } else {
      for (const std::uintptr_t frame : *frames) {
        text.append(std::format(L"  {}\n", modules->Describe(frame)));
      }
    }
    Print(text);
  }
  native::TerminateThisProcess(kHangExitCode);
}

}  // namespace qi::test_main
