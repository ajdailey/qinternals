#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <type_traits>
#include <utility>

#include "qi/common/log_sink.h"
#include "qi/native/threads.h"

namespace qi::workers {

namespace detail {
class ThreadRegistry;
struct ThreadEntry;
}  // namespace detail

enum class CallOutcome : std::uint8_t {
  kCompleted,
  kAbandoned,  // Ended at the deadline inside its blocking call; the thread was replaced.
  kFailed,     // The call threw or ran InCall::Run twice; logged at ERROR.
  kStopped,    // Shutdown has begun and the worker thread is gone; the call did not run.
};

// The state a call shares with the worker. TerminableWorker ends the thread only between Enter
// and a Leave that has not yet run.
enum class CallState : std::uint8_t { kQueued, kInCall, kLeft, kAbandoned };

// Handed to a call: Run marks the one region in which the thread can be ended. A call runs it at
// most once; a second Run does not run its callable and fails the call (CallOutcome::kFailed),
// since the deadline is armed once per call.
class InCall {
 public:
  InCall(std::atomic<CallState>& state, const native::KernelEvent& entered) noexcept
      : state_(&state), entered_(&entered) {}

  // Runs `blocking` with the deadline armed. `blocking` holds no lock and allocates nothing: it
  // is the blocking system call alone. Must not throw.
  template <typename Blocking>
  void Run(Blocking&& blocking) noexcept {
    static_assert(std::is_nothrow_invocable_v<Blocking>);
    if (!Enter()) {
      return;
    }
    std::forward<Blocking>(blocking)();
    Leave();
  }

  // True when Run was called again within the same call.
  [[nodiscard]] bool reused() const noexcept { return reused_; }

 private:
  // False, and reused() true, when this call already entered.
  [[nodiscard]] bool Enter() noexcept;
  // Parks the thread when the caller has abandoned the call: it is about to be ended.
  void Leave() noexcept;

  std::atomic<CallState>* state_;
  const native::KernelEvent* entered_;
  bool reused_ = false;
};

// One dedicated thread for calls that can block forever with no way to cancel them
// (NtQueryObject on a handle with pending synchronous I/O). Call waits without bound until the
// call has entered InCall::Run; from then the deadline runs, and past it the thread is ended
// with TerminateThread and a new one started. A thread that has not entered is never ended: it
// can be in thread start-up holding the loader lock. Calls run one at a time; Workers owns the
// object.
class TerminableWorker {
 public:
  using CallFunction = std::move_only_function<void(InCall&)>;

  TerminableWorker(detail::ThreadRegistry& registry, std::wstring name,
                   std::chrono::milliseconds deadline, LogSink& log);
  TerminableWorker(const TerminableWorker&) = delete;
  TerminableWorker& operator=(const TerminableWorker&) = delete;
  TerminableWorker(TerminableWorker&&) = delete;
  TerminableWorker& operator=(TerminableWorker&&) = delete;
  ~TerminableWorker();

  // Runs `call` on the worker thread and waits for it, from a worker thread only. `deadline`
  // shortens this call's; the worker's own is the longest.
  [[nodiscard]] CallOutcome Call(CallFunction call,
                                 std::optional<std::chrono::milliseconds> deadline = std::nullopt);

  // Calls abandoned so far.
  [[nodiscard]] std::uint64_t abandoned() const noexcept { return abandoned_.load(); }
  [[nodiscard]] std::chrono::milliseconds deadline() const noexcept { return deadline_; }
  // Whether a call is inside InCall::Run now: from here its deadline runs.
  [[nodiscard]] bool in_call() const noexcept { return state_.load() == CallState::kInCall; }
  // Threads started so far, replacements included.
  [[nodiscard]] std::uint64_t threads_started() const noexcept { return started_.load(); }

 private:
  void Run(const std::stop_token& stop);
  // Waits for the queued call to finish or be abandoned at `deadline`.
  [[nodiscard]] CallOutcome Await(std::chrono::milliseconds deadline);
  // Starts a worker thread, with mutex_ held; false once the registry refuses new threads.
  [[nodiscard]] bool StartThread();

  detail::ThreadRegistry* registry_;
  std::wstring name_;
  std::chrono::milliseconds deadline_;
  LogSink* log_;
  native::KernelEvent entered_;
  native::KernelEvent done_;
  std::atomic<CallState> state_{CallState::kQueued};
  std::atomic<std::uint64_t> abandoned_{0};
  std::atomic<std::uint64_t> started_{0};
  std::atomic<bool> failed_{false};

  // Lock order: mutex_, then the registry's.
  std::mutex mutex_;
  std::condition_variable_any changed_;
  bool busy_ = false;                      // A Call is in progress.
  CallFunction* pending_ = nullptr;        // The call waiting for the worker thread.
  detail::ThreadEntry* thread_ = nullptr;  // The current worker thread; null when none runs.
};

}  // namespace qi::workers
