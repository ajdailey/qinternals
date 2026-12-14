#include "qi/workers/dispatch_watchdog.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>

#include "qi/common/log_sink.h"
#include "qi/native/stack_capture.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/workers.h"

namespace qi::workers {

using Clock = std::chrono::steady_clock;

struct DispatchWatchdog::State {
  Dispatcher* dispatcher = nullptr;
  LogSink* log = nullptr;
  std::uint32_t thread_id = 0;
  WatchdogConfig config;
  std::atomic<std::uint64_t> stalls{0};
  std::mutex mutex;  // Guards the members below; held for no call.
  bool outstanding = false;
  bool reported = false;
  Clock::time_point posted_at;
};

namespace {

[[nodiscard]] long long Milliseconds(Clock::duration duration) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
}

// The stalled thread's frames, innermost first, or the reason there are none.
[[nodiscard]] std::wstring StackOf(std::uint32_t thread_id) {
  const auto modules = native::ModuleMap::OfThisProcess();
  if (!modules) {
    return modules.error().ToString();
  }
  const std::unique_ptr<native::StackCapture> capture = native::MakeStackCapture();
  const auto frames = capture->CaptureById(thread_id, *modules);
  if (!frames) {
    return frames.error().ToString();
  }
  std::wstring text;
  for (const std::uintptr_t address : *frames) {
    text.append(text.empty() ? L"" : L" < ").append(modules->Describe(address));
  }
  return text;
}

// Runs on the dispatcher's thread.
void ProbeArrived(const std::shared_ptr<DispatchWatchdog::State>& state) {
  Clock::duration waited{};
  bool reported = false;
  {
    const std::scoped_lock lock(state->mutex);
    state->outstanding = false;
    waited = Clock::now() - state->posted_at;
    reported = state->reported;
  }
  if (reported && state->log->Enabled(LogLevel::kWarn)) {
    state->log->Write(LogLevel::kWarn, L"watchdog",
                      std::format(L"dispatch delayed {} ms", Milliseconds(waited)));
  }
}

// Posts a probe unless one is queued.
void Post(const std::shared_ptr<DispatchWatchdog::State>& state) {
  {
    const std::scoped_lock lock(state->mutex);
    if (state->outstanding) {
      return;
    }
    state->outstanding = true;
    state->reported = false;
    state->posted_at = Clock::now();
  }
  state->dispatcher->Post(L"watchdog probe", [state] { ProbeArrived(state); });
}

// Reports a probe queued past the threshold, once per probe.
void Check(const std::shared_ptr<DispatchWatchdog::State>& state) {
  Clock::duration waited{};
  {
    const std::scoped_lock lock(state->mutex);
    if (!state->outstanding || state->reported) {
      return;
    }
    waited = Clock::now() - state->posted_at;
    if (waited <= state->config.threshold) {
      return;
    }
    state->reported = true;
  }
  ++state->stalls;
  if (state->log->Enabled(LogLevel::kWarn)) {
    state->log->Write(
        LogLevel::kWarn, L"watchdog",
        std::format(L"dispatch stalled {} ms; thread {} stack: {}", Milliseconds(waited),
                    state->thread_id, StackOf(state->thread_id)));
  }
}

// Waits `duration` or until `stop`; false once stopped.
[[nodiscard]] bool Pause(const std::stop_token& stop, Clock::duration duration) {
  std::mutex mutex;
  std::condition_variable_any never;
  std::unique_lock lock(mutex);
  return !never.wait_for(lock, stop, duration, [] { return false; }) && !stop.stop_requested();
}

}  // namespace

DispatchWatchdog::DispatchWatchdog(Workers& workers, Dispatcher& dispatcher, LogSink& log,
                                   std::uint32_t thread_id, WatchdogConfig config)
    : state_(std::make_shared<State>()) {
  state_->dispatcher = &dispatcher;
  state_->log = &log;
  state_->thread_id = thread_id;
  state_->config = config;
  static_cast<void>(workers.Dedicated(L"watchdog", [state = state_](const std::stop_token& stop) {
    const Clock::duration rest = state->config.period > state->config.threshold
                                     ? state->config.period - state->config.threshold
                                     : Clock::duration::zero();
    for (;;) {
      Post(state);
      if (!Pause(stop, state->config.threshold + std::chrono::milliseconds(1))) {
        return;
      }
      Check(state);
      if (!Pause(stop, rest)) {
        return;
      }
    }
  }));
}

std::uint64_t DispatchWatchdog::stalls() const noexcept { return state_->stalls.load(); }

}  // namespace qi::workers
