#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/native/threads.h"
#include "qi/workers/operation.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/terminable.h"

namespace qi::workers {

namespace detail {
class ForwardingLogSink;
class Pool;
class Timer;
}  // namespace detail

enum class Pool : std::uint8_t {
  kCpu,  // Sorting, filtering, diffs: sized to the logical processor count.
  kIo,   // System queries, file and symbol work.
};

enum class Priority : std::uint8_t {
  kNormal,
  kLazy,  // Enrichment for rows on screen: runs in THREAD_MODE_BACKGROUND until the shutdown.
};

// What becomes of a task still queued at shutdown step 2.
enum class AtStop : std::uint8_t {
  kCancel,  // It ends canceled.
  // It runs inside the step-3 join, and the shutdown never stops its token: short work whose loss
  // the user would notice (the settings save).
  kRun,
};

inline constexpr std::chrono::milliseconds kDefaultJoinBound{5000};
inline constexpr std::chrono::milliseconds kDefaultSystemEndJoinBound{3000};
inline constexpr std::chrono::milliseconds kDefaultCallDeadline{250};
inline constexpr std::chrono::milliseconds kDefaultReleaseBound{500};
inline constexpr std::chrono::milliseconds kDefaultReleaseWorkLeast{300};

struct Config {
  std::size_t cpu_threads = 0;  // 0: std::thread::hardware_concurrency(), at least 1.
  std::size_t io_threads = 4;
  std::chrono::milliseconds join_bound = kDefaultJoinBound;
  // The whole of step 3 for kConsoleClose, kLogoff, kSystemShutdown and kEndSession, whose process
  // Windows can end about 5 s after the event: steps 4 and 5 need the rest.
  std::chrono::milliseconds system_end_join_bound = kDefaultSystemEndJoinBound;
  // How long the shutdown waits, after step 5, for the DedicatedAbandonable threads (never past
  // the time the join has) and then for the DedicatedUntilRelease threads to end.
  std::chrono::milliseconds release_bound = kDefaultReleaseBound;
  // What the join leaves of its time to the release work (AddReleaseWork), when there is some: a
  // thread that outlives the join does not cost the user the last settings save.
  std::chrono::milliseconds release_work_least = kDefaultReleaseWorkLeast;
  // Runs on the starting thread before each thread start; a throw is a thread that did not start.
  // Set by tests only.
  std::function<void()> before_thread_start{};
  // Runs first on each Dedicated, DedicatedUntilRelease and DedicatedAbandonable thread, before
  // its task's stop check and outside the task wrapper: it must not throw. Set by tests only.
  std::function<void()> before_dedicated_task{};
  // Runs first in each Submit, one Every makes included, with the task's name, on the submitting
  // thread. Set by tests only.
  std::function<void(std::wstring_view name)> before_submit{};
  // How the joins raise a thread's priority, on the thread that runs the shutdown. Set by tests
  // only.
  std::function<Result<void>(native::ThreadHandle)> raise_priority = &native::RaiseToNormalPriority;
};

using Task = std::move_only_function<void(std::stop_token)>;
// File work of shutdown step 5 (Workers::AddReleaseWork).
using ReleaseWork = std::move_only_function<void(LogSink& log)>;

// Stops a Workers::Every entry. Does not outlive its Workers.
class TimerHandle {
 public:
  TimerHandle() noexcept = default;
  TimerHandle(detail::Timer* timer, std::uint64_t id) noexcept : timer_(timer), id_(id) {}

  // An entry already due when Cancel runs can submit once more.
  void Cancel() const;
  // False when Every was refused (shutdown had begun).
  [[nodiscard]] bool valid() const noexcept { return id_ != 0; }

 private:
  detail::Timer* timer_ = nullptr;
  std::uint64_t id_ = 0;
};

// The owner of every thread QInternals starts: the CPU and I/O pools, dedicated threads, the
// terminable workers and the qi-timer thread, each named qi-<role>[-n]. Each program's entry
// point creates one and ends it with Shutdown. Every task runs inside the task wrapper (no
// exception leaves a thread) with a std::stop_token that Cancel and the shutdown both stop, the
// shutdown not for AtStop::kRun.
//
// Shutdown(trigger) is the one stop path. The first call runs the steps in order: 1 stop new
// operations, 2 cancel, 3 join every thread within Config::join_bound
// (Config::system_end_join_bound where Windows can end the process) of the shutdown's start, which
// holds the deadline of a terminable call blocked then, 4 stop sessions, 5 release; steps 1, 2, 4
// and 5 also run the steps components registered for them, in reverse order of registration. A
// later call on the thread running the shutdown returns at once; a later call on another thread
// waits until the first has finished, so a console handler does not return (and let the system end
// the process) mid-shutdown. Past the join bound, each thread that has not exited is logged at WARN
// with its task and stack, steps 4 and 5 run, and the process ends with
// kShutdownIncompleteExitCode. Step 5 begins with the release work (AddReleaseWork), which ends or
// is left behind within what is left of that bound; the join ends Config::release_work_least
// earlier when there is release work. After step 5, on both paths, the DedicatedAbandonable threads
// and then the DedicatedUntilRelease threads are stopped and waited for, each at most
// Config::release_bound, the first also no longer than that bound.
class Workers {
 public:
  Workers(const Config& config, LogSink& log);
  Workers(const Workers&) = delete;
  Workers& operator=(const Workers&) = delete;
  Workers(Workers&&) = delete;
  Workers& operator=(Workers&&) = delete;
  // Shutdown(Trigger::kFatalError): runs the shutdown, or waits for one in progress.
  ~Workers();

  // Queues `task` on `pool`; refused (OperationStatus::kRefused) once shutdown began. kLazy
  // applies to the I/O pool. Throws, and `task` never runs, when the pool has no thread and cannot
  // start one.
  OperationHandle Submit(Pool pool, std::wstring name, Task task,
                         Priority priority = Priority::kNormal, AtStop at_stop = AtStop::kCancel);
  // Runs `task` on a thread of its own named qi-<role>, for a loop that blocks (an ETW consumer
  // in ProcessTrace). The thread ends when the task returns.
  OperationHandle Dedicated(const std::wstring& role, Task task);
  // Dedicated for a thread the shutdown's other steps depend on (the log writer): its stop token
  // stops after step 5 instead of at step 2, and step 3 does not wait for it. The task runs also
  // when its thread is first scheduled after that stop. The shutdown then waits for it at most
  // Config::release_bound; past that it ends the process with kShutdownIncompleteExitCode.
  OperationHandle DedicatedUntilRelease(const std::wstring& role, Task task);
  // Dedicated for a call that can block without end and must not be terminated
  // (LookupAccountSidW waiting on a domain controller: LSA RPC state): its stop token stops after
  // step 5, and step 3 does not wait for it. The shutdown then waits for it at most
  // Config::release_bound; a thread still running is logged at INFO and left to end with the
  // process, with no change to the exit code. The task and everything it uses must not depend on
  // Workers or the LogSink outliving it: hold them by shared_ptr.
  OperationHandle DedicatedAbandonable(const std::wstring& role, Task task);
  // Submits `task` to `pool` every `period`, skipping a period while the previous run is queued
  // or running.
  TimerHandle Every(std::chrono::milliseconds period, Pool pool, std::wstring name,
                    std::move_only_function<void(std::stop_token)> task);
  // A worker thread named qi-<role> for calls that can block without end; owned by Workers.
  // `deadline` is shorter than Config::join_bound, so the shutdown can end a blocked call.
  TerminableWorker& Terminable(const std::wstring& role,
                               std::chrono::milliseconds deadline = kDefaultCallDeadline,
                               std::size_t most_running_on = TerminableWorker::kMostRunningOn);

  // Registers `step` for `phase`; ignored once shutdown began. A step that throws is logged at
  // ERROR and the shutdown continues.
  void AddShutdownStep(Phase phase, std::wstring name, std::move_only_function<void()> step);
  // When the steps of the phase that runs, or ran last, began: a step adds a bound to it that every
  // step of the phase shares. For the thread that runs the shutdown.
  [[nodiscard]] std::chrono::steady_clock::time_point phase_began() const noexcept {
    return phase_began_;
  }
  // Registers file work for the start of step 5, each on a thread of its own named qi-<role>: a
  // server that does not answer can hold it without end. `prepare` runs on the shutdown's thread,
  // must not block, and returns the work, or none when there is nothing to do. The shutdown waits
  // for all of them until its time (class comment) is up, and at least
  // Config::release_work_least, also when step 4 took longer; one still running is
  // logged at INFO and left to end with the process, with no change to the exit code. The work must
  // own what it uses, log to the sink it is given only, and leave files whole wherever it is cut
  // off. Ignored once the shutdown began.
  void AddReleaseWork(std::wstring role, std::move_only_function<ReleaseWork()> prepare);
  // The one stop path (class comment). Throws std::logic_error on a Workers thread.
  void Shutdown(Trigger trigger);

 private:
  struct Step {
    Phase phase;
    std::wstring name;
    std::move_only_function<void()> run;
  };
  struct Release {
    std::wstring role;
    std::move_only_function<ReleaseWork()> prepare;
  };
  enum class ShutdownState : std::uint8_t { kNotStarted, kRunning, kDone };

  void RunPhase(Phase phase, std::wstring_view description);
  // Runs the release work and waits for it until deadline_, at least release_least_.
  void RunReleaseWork();
  void StartReleaseWork(Release& release);
  // Joins until `bound` after the shutdown's start; returns when no thread is left.
  void ReportSurvivors(std::chrono::milliseconds bound);
  // Stops the DedicatedUntilRelease threads and waits for them; true when all ended in time.
  [[nodiscard]] bool StopUntilRelease();
  // Stops the DedicatedAbandonable threads, waits for them, and logs each one left running.
  void StopAbandonable();
  [[nodiscard]] OperationHandle StartDedicated(const std::wstring& role, Task task,
                                               std::uint8_t group);
  void Log(LogLevel level, std::wstring_view line) const noexcept;

  Config config_;
  LogSink* log_;
  std::stop_source release_stop_;  // Stopped after step 5.
  std::stop_source abandon_stop_;  // Stopped after step 5, before release_stop_.
  // log_ for the thread registry and abandonable tasks; detached when StopAbandonable returns.
  std::shared_ptr<detail::ForwardingLogSink> forward_log_;
  std::shared_ptr<detail::ThreadRegistry> registry_;
  std::unique_ptr<detail::Pool> cpu_;
  std::unique_ptr<detail::Pool> io_;
  std::unique_ptr<detail::Timer> timer_;

  std::mutex mutex_;  // Guards the members below.
  std::condition_variable shutdown_done_;
  std::list<std::unique_ptr<TerminableWorker>> terminables_;
  std::vector<Step> steps_;
  std::vector<Release> release_work_;
  ShutdownState shutdown_ = ShutdownState::kNotStarted;
  std::thread::id shutdown_thread_;

  // The shutdown's thread's own.
  std::chrono::steady_clock::time_point phase_began_;
  // Of the join, the release work and StopAbandonable.
  std::chrono::steady_clock::time_point deadline_;
  std::chrono::milliseconds release_least_{0};  // 0 without release work.
};

}  // namespace qi::workers
