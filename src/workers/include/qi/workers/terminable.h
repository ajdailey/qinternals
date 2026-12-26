#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/native/system_calls.h"
#include "qi/native/threads.h"

namespace qi::workers {

namespace detail {
class ThreadRegistry;
struct ThreadEntry;
}  // namespace detail

enum class CallOutcome : std::uint8_t {
  kCompleted,
  kAbandoned,  // Given up at the deadline inside its blocking call; the thread was replaced.
  kFailed,     // The call threw or ran InCall::Run twice; logged at ERROR.
  kStopped,    // The shutdown or the caller's stop came first; the call did not run.
  kRefused,    // Too many threads of abandoned calls still run; the call did not run.
};

// The state a call shares with the worker. TerminableWorker ends the thread only between Enter
// and a Leave that has not yet run.
enum class CallState : std::uint8_t { kQueued, kInCall, kLeft, kAbandoned };

// Handed to a call: Run marks the one region in which the thread can be ended. A call runs it at
// most once; a second Run does not run its callable and fails the call (CallOutcome::kFailed),
// since the deadline is armed once per call.
class InCall {
 public:
  InCall(std::atomic<CallState>& state, const native::KernelEvent& entered,
         const std::stop_token& stop) noexcept
      : state_(&state), entered_(&entered), stop_(&stop) {}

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
  // The worker thread's stop token: requested when the shutdown begins.
  [[nodiscard]] const std::stop_token& stop() const noexcept { return *stop_; }

 private:
  // False, and reused() true, when this call already entered.
  [[nodiscard]] bool Enter() noexcept;
  // Parks the thread when the caller has abandoned the call: it is about to be ended.
  void Leave() noexcept;

  std::atomic<CallState>* state_;
  const native::KernelEvent* entered_;
  const std::stop_token* stop_;
  bool reused_ = false;
};

// Handed to a call of many steps (TerminableWorker::CallSteps): each Run is a region in which the
// thread can be ended, each with the whole deadline. Between them it is never ended.
class Steps final : public native::SystemCalls {
 public:
  // The count of steps entered and whether one runs, in one value, so the caller gives up the very
  // step it has seen for the deadline. Never reset: an earlier call's thread finds another value.
  static constexpr std::uint64_t kInStep = 1;
  static constexpr std::uint64_t kAbandoned = 2;
  static constexpr std::uint64_t kNextStep = 4;

  // `most`: of the time in steps together. Both states outlive every thread that uses them.
  Steps(std::atomic<std::uint64_t>& step, const std::atomic<bool>& stopped,
        const std::stop_token& shutdown, std::chrono::milliseconds most) noexcept
      : step_(&step), stopped_(&stopped), shutdown_(&shutdown), most_(most) {}

  // Fails with ERROR_CANCELLED once the call was stopped or the shutdown began, and with
  // ERROR_TIMEOUT once its steps took their time.
  [[nodiscard]] Result<void> Run(const std::function<void()>& call) const override;

 private:
  std::atomic<std::uint64_t>* step_;
  const std::atomic<bool>* stopped_;
  const std::stop_token* shutdown_;
  std::chrono::milliseconds most_;
  mutable std::chrono::steady_clock::duration spent_{};
};

// One dedicated thread for calls that can block forever with no way to cancel them
// (NtQueryObject on a handle with pending synchronous I/O). Call waits without bound until the
// call has entered InCall::Run; from then the deadline runs, and past it the thread is ended
// with TerminateThread and a new one started. A thread that has not entered is never ended: it
// can be in thread start-up holding the loader lock. One that waits inside the kernel where it
// cannot be interrupted is left to end when that wait does. Calls run one at a time; Workers owns
// the object.
class TerminableWorker {
 public:
  using CallFunction = std::move_only_function<void(InCall&)>;

  // The default for the threads of abandoned calls that may still run.
  static constexpr std::size_t kMostRunningOn = 256;

  // With `most_running_on` of those threads every call is refused.
  TerminableWorker(detail::ThreadRegistry& registry, std::wstring name,
                   std::chrono::milliseconds deadline, LogSink& log,
                   std::size_t most_running_on = kMostRunningOn);
  TerminableWorker(const TerminableWorker&) = delete;
  TerminableWorker& operator=(const TerminableWorker&) = delete;
  TerminableWorker(TerminableWorker&&) = delete;
  TerminableWorker& operator=(TerminableWorker&&) = delete;
  ~TerminableWorker();

  // Runs `call` on the worker thread and waits for it, from a worker thread only. `deadline`
  // shortens this call's; the worker's own is the longest. `written` is what the blocking call
  // writes to: the worker keeps it while the thread of the abandoned call still runs.
  [[nodiscard]] CallOutcome Call(CallFunction call,
                                 std::optional<std::chrono::milliseconds> deadline = std::nullopt,
                                 std::shared_ptr<const void> written = {});

  using StepsFunction = std::move_only_function<void(const Steps&)>;
  // The time all steps of one call can take together.
  static constexpr std::chrono::milliseconds kMostStepTime{5000};
  // Runs `call`, whose system calls are Steps: one that is inside the same step for the deadline
  // (and an eighth of it at most) is abandoned. No step begins once `stop` is requested or the
  // steps took `most`: `call` then ends by itself, with kCompleted. A `stop` while an earlier call
  // runs gives kStopped. What an abandoned call wrote outside its steps is whole, and what it holds
  // is never freed: it keeps little.
  [[nodiscard]] CallOutcome CallSteps(StepsFunction call, const std::stop_token& stop,
                                      std::chrono::milliseconds most = kMostStepTime);

  // Calls abandoned so far.
  [[nodiscard]] std::uint64_t abandoned() const noexcept { return abandoned_.load(); }
  [[nodiscard]] std::chrono::milliseconds deadline() const noexcept { return deadline_; }
  // Whether a call is inside InCall::Run now: from here its deadline runs.
  [[nodiscard]] bool in_call() const noexcept { return state_.load() == CallState::kInCall; }
  // Threads started so far, replacements included.
  [[nodiscard]] std::uint64_t threads_started() const noexcept { return started_.load(); }

 private:
  void Run(const std::stop_token& stop);
  // Hands `call` to the worker thread, once the calls before it are done, and gives what `await`
  // returns; kStopped when `stop` is requested during that wait.
  [[nodiscard]] CallOutcome Queue(CallFunction call, const std::stop_token& stop,
                                  const std::function<CallOutcome()>& await);
  // Waits for the queued call to finish or be abandoned at `deadline`.
  [[nodiscard]] CallOutcome Await(std::chrono::milliseconds deadline,
                                  std::shared_ptr<const void> written);
  [[nodiscard]] CallOutcome AwaitSteps(const std::stop_token& stop);
  [[nodiscard]] CallOutcome Finished() const noexcept {
    return failed_.load() ? CallOutcome::kFailed : CallOutcome::kCompleted;
  }
  // Ends the thread, which is in a region it can be ended in, and starts another.
  void Abandon(std::chrono::milliseconds deadline, std::shared_ptr<const void> written);
  // Whether a thread runs or could be started, with mutex_ held.
  [[nodiscard]] bool Ready();
  // Starts a worker thread, with mutex_ held; false once the registry refuses new threads.
  [[nodiscard]] bool StartThread();

  detail::ThreadRegistry* registry_;
  std::wstring name_;
  std::chrono::milliseconds deadline_;
  LogSink* log_;
  std::size_t most_running_on_;
  native::KernelEvent entered_;
  native::KernelEvent done_;
  std::atomic<CallState> state_{CallState::kQueued};
  std::atomic<std::uint64_t> step_{0};      // Steps' state,
  std::atomic<bool> steps_stopped_{false};  // and whether the call may begin no more of them.
  std::atomic<std::uint64_t> abandoned_{0};
  std::atomic<std::uint64_t> started_{0};
  std::atomic<bool> failed_{false};

  // Lock order: mutex_, then the registry's.
  std::mutex mutex_;
  std::condition_variable_any changed_;
  bool busy_ = false;                      // A Call is in progress.
  CallFunction* pending_ = nullptr;        // The call waiting for the worker thread.
  detail::ThreadEntry* thread_ = nullptr;  // The current worker thread; null when none runs.
  // The threads of abandoned calls that had not ended.
  struct RunningOn {
    native::OwnedThreadHandle thread;
    std::shared_ptr<const void> written;
  };
  std::vector<RunningOn> running_on_;
};

}  // namespace qi::workers
