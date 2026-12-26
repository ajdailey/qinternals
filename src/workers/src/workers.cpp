#include "qi/workers/workers.h"

#include <wil/resource.h>

#include <algorithm>
#include <atomic>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <utility>

#include "forwarding_log_sink.h"
#include "operation.h"
#include "pool.h"
#include "qi/common/exception_text.h"
#include "qi/native/stack_capture.h"
#include "task_wrapper.h"
#include "thread_registry.h"
#include "timer.h"

namespace qi::workers {
namespace {

[[nodiscard]] std::size_t CpuThreads(std::size_t configured) {
  if (configured != 0) {
    return configured;
  }
  return std::max<std::size_t>(std::thread::hardware_concurrency(), 1);
}

// A task Workers::Every submits; `in_flight` skips a period while the previous run is queued or
// running.
struct Repeating {
  std::move_only_function<void(std::stop_token)> task;
  std::atomic<bool> in_flight{false};
};

// Whether Windows can end the process about 5 s after this event (HandlerRoutine, WM_ENDSESSION).
[[nodiscard]] bool SystemCanEndProcess(Trigger trigger) noexcept {
  return trigger == Trigger::kConsoleClose || trigger == Trigger::kLogoff ||
         trigger == Trigger::kSystemShutdown || trigger == Trigger::kEndSession;
}

}  // namespace

void TimerHandle::Cancel() const {
  if (timer_ != nullptr && id_ != 0) {
    timer_->Remove(id_);
  }
}

Workers::Workers(const Config& config, LogSink& log)
    : config_(config),
      log_(&log),
      forward_log_(std::make_shared<detail::ForwardingLogSink>(log)),
      registry_(std::make_shared<detail::ThreadRegistry>(forward_log_, config.before_thread_start,
                                                         config.raise_priority)),
      cpu_(std::make_unique<detail::Pool>(*registry_, L"qi-cpu", CpuThreads(config.cpu_threads),
                                          log)),
      io_(std::make_unique<detail::Pool>(*registry_, L"qi-io",
                                         std::max<std::size_t>(config.io_threads, 1), log)),
      timer_(std::make_unique<detail::Timer>(*registry_, log)) {
  if (const std::optional<Error> probe = native::StackCaptureProbeFailure()) {
    Log(LogLevel::kWarn,
        std::format(L"stack capture probe failed, stacks use the walker: {}", probe->ToString()));
  }
}

Workers::~Workers() {
  // Runs the shutdown, or waits for one running on another thread before the members go.
  try {
    Shutdown(Trigger::kFatalError);
  } catch (...) {
    Log(LogLevel::kError, L"shutdown from the Workers destructor failed");
  }
}

void Workers::Log(LogLevel level, std::wstring_view line) const noexcept {
  if (log_->Enabled(level)) {
    log_->Write(level, detail::kLogComponent, line);
  }
}

OperationHandle Workers::Submit(Pool pool, std::wstring name, Task task, Priority priority,
                                AtStop at_stop) {
  if (config_.before_submit) {
    config_.before_submit(name);
  }
  const bool runs_at_stop = at_stop == AtStop::kRun;
  auto operation = std::make_shared<detail::Operation>(
      std::move(name), runs_at_stop ? std::stop_token() : registry_->token());
  OperationHandle handle(operation);
  bool open = false;
  {
    const std::scoped_lock lock(mutex_);
    open = shutdown_ == ShutdownState::kNotStarted;
  }
  detail::Pool& target = pool == Pool::kCpu ? *cpu_ : *io_;
  if (!open || !target.Enqueue({.operation = operation,
                                .body = std::move(task),
                                .background = pool == Pool::kIo && priority == Priority::kLazy,
                                .runs_at_stop = runs_at_stop})) {
    operation->status.store(OperationStatus::kRefused);
  }
  return handle;
}

OperationHandle Workers::Dedicated(const std::wstring& role, Task task) {
  return StartDedicated(role, std::move(task),
                        static_cast<std::uint8_t>(detail::JoinGroup::kStep3));
}

OperationHandle Workers::DedicatedUntilRelease(const std::wstring& role, Task task) {
  return StartDedicated(role, std::move(task),
                        static_cast<std::uint8_t>(detail::JoinGroup::kUntilRelease));
}

OperationHandle Workers::DedicatedAbandonable(const std::wstring& role, Task task) {
  return StartDedicated(role, std::move(task),
                        static_cast<std::uint8_t>(detail::JoinGroup::kAbandonable));
}

OperationHandle Workers::StartDedicated(const std::wstring& role, Task task, std::uint8_t group) {
  const auto join_group = static_cast<detail::JoinGroup>(group);
  std::stop_token token = registry_->token();
  if (join_group == detail::JoinGroup::kUntilRelease) {
    token = release_stop_.get_token();
  } else if (join_group == detail::JoinGroup::kAbandonable) {
    token = abandon_stop_.get_token();
  }
  auto operation = std::make_shared<detail::Operation>(role, std::move(token));
  OperationHandle handle(operation);
  bool open = false;
  {
    const std::scoped_lock lock(mutex_);
    open = shutdown_ == ShutdownState::kNotStarted;
  }
  detail::ThreadEntry* entry = nullptr;
  if (open) {
    // An abandonable thread can outlive Workers and the program's LogSink: it logs through
    // forward_log_, which it holds, and the registry outlives it through its own reference.
    std::shared_ptr<LogSink> forward =
        join_group == detail::JoinGroup::kAbandonable ? forward_log_ : nullptr;
    const detail::StoppedBefore stopped = join_group == detail::JoinGroup::kUntilRelease
                                              ? detail::StoppedBefore::kRun
                                              : detail::StoppedBefore::kSkip;
    entry = registry_->Start(
        std::format(L"qi-{}", role),
        [registry = registry_.get(), log = log_, forward = std::move(forward), operation, stopped,
         before = config_.before_dedicated_task, body = std::move(task)](
            detail::ThreadEntry& self, const std::stop_token& /*stop*/) mutable {
          registry->SetTask(&self, operation->name);
          if (before) {
            before();
          }
          detail::RunTask(*operation, body, false, stopped, forward ? *forward : *log);
        },
        join_group);
  }
  if (entry == nullptr) {
    operation->status.store(OperationStatus::kRefused);
  }
  return handle;
}

TimerHandle Workers::Every(std::chrono::milliseconds period, Pool pool, std::wstring name,
                           std::move_only_function<void(std::stop_token)> task) {
  auto repeating = std::make_shared<Repeating>();
  repeating->task = std::move(task);
  const std::uint64_t id = timer_->Add(period, [this, pool, name = std::move(name), repeating] {
    if (repeating->in_flight.exchange(true)) {
      return;
    }
    // A Submit that throws leaves no task to clear in_flight.
    auto not_submitted = wil::scope_exit([&repeating] { repeating->in_flight.store(false); });
    static_cast<void>(Submit(pool, name, [repeating](std::stop_token stop) {
      const auto clear = wil::scope_exit([&repeating] { repeating->in_flight.store(false); });
      repeating->task(std::move(stop));
    }));
    not_submitted.release();
  });
  return {id == 0 ? nullptr : timer_.get(), id};
}

TerminableWorker& Workers::Terminable(const std::wstring& role,
                                      std::chrono::milliseconds deadline) {
  auto worker =
      std::make_unique<TerminableWorker>(*registry_, std::format(L"qi-{}", role), deadline, *log_);
  const std::scoped_lock lock(mutex_);
  return *terminables_.emplace_back(std::move(worker));
}

void Workers::AddShutdownStep(Phase phase, std::wstring name,
                              std::move_only_function<void()> step) {
  const std::scoped_lock lock(mutex_);
  if (shutdown_ == ShutdownState::kNotStarted) {
    steps_.push_back({.phase = phase, .name = std::move(name), .run = std::move(step)});
  }
}

void Workers::AddReleaseWork(std::wstring role, std::move_only_function<ReleaseWork()> prepare) {
  const std::scoped_lock lock(mutex_);
  if (shutdown_ == ShutdownState::kNotStarted) {
    release_work_.push_back({.role = std::move(role), .prepare = std::move(prepare)});
  }
}

void Workers::StartReleaseWork(Release& release) {
  ReleaseWork work = release.prepare();
  if (!work) {
    return;
  }
  auto operation = std::make_shared<detail::Operation>(release.role, std::stop_token());
  static_cast<void>(registry_->Start(
      std::format(L"qi-{}", release.role),
      [registry = registry_.get(), log = forward_log_, operation, work = std::move(work)](
          detail::ThreadEntry& self, const std::stop_token& /*stop*/) mutable {
        registry->SetTask(&self, operation->name);
        detail::TaskBody body = [&work, &log](const std::stop_token& /*stop*/) { work(*log); };
        detail::RunTask(*operation, body, false, detail::StoppedBefore::kRun, *log);
      },
      detail::JoinGroup::kReleaseWork));
}

void Workers::RunReleaseWork() {
  // release_work_ no longer changes, as steps_.
  for (Release& release : std::ranges::reverse_view(release_work_)) {
    try {
      StartReleaseWork(release);
    } catch (...) {
      Log(LogLevel::kError,
          std::format(L"shutdown step 5 ({}) failed: {}", release.role, CurrentExceptionText()));
    }
  }
  for (const detail::Survivor& survivor :
       registry_->JoinUntil(std::max(deadline_, std::chrono::steady_clock::now() + release_least_),
                            detail::JoinGroup::kReleaseWork)) {
    Log(LogLevel::kInfo,
        std::format(L"shutdown: {} still running when the time of step 5 was up; left to end with "
                    L"the process",
                    survivor.name));
  }
}

void Workers::RunPhase(Phase phase, std::wstring_view description) {
  Log(LogLevel::kDebug, std::format(L"shutdown step {}: {}", static_cast<int>(phase), description));
  phase_began_ = std::chrono::steady_clock::now();
  // steps_ no longer changes: AddShutdownStep ignores steps once the shutdown began.
  for (Step& step : std::ranges::reverse_view(steps_)) {
    if (step.phase != phase) {
      continue;
    }
    try {
      step.run();
    } catch (...) {
      Log(LogLevel::kError,
          std::format(L"shutdown step {} ({}) failed: {}", static_cast<int>(phase), step.name,
                      CurrentExceptionText()));
    }
  }
}

void Workers::ReportSurvivors(std::chrono::milliseconds bound) {
  const std::vector<detail::Survivor> survivors = registry_->JoinUntil(deadline_ - release_least_);
  if (survivors.empty()) {
    return;
  }
  // The module list is read before any thread is suspended.
  const Result<native::ModuleMap> modules = native::ModuleMap::OfThisProcess();
  const std::unique_ptr<native::StackCapture> capture = native::MakeStackCapture();
  for (const detail::Survivor& survivor : survivors) {
    std::wstring stack;
    if (!modules) {
      stack = modules.error().ToString();
    } else if (!survivor.handle) {
      stack = L"no thread handle";
    } else if (const Result<std::span<const std::uintptr_t>> frames =
                   capture->Capture(survivor.handle->get(), *modules);
               !frames) {
      stack = frames.error().ToString();
    } else {
      for (const std::uintptr_t frame : *frames) {
        stack.append(stack.empty() ? L"" : L" < ").append(modules->Describe(frame));
      }
      if (const std::optional<std::uint32_t> fault = capture->fault()) {
        stack.append(std::format(L" (stack cut short by exception 0x{:08X})", *fault));
      }
    }
    Log(LogLevel::kWarn, std::format(L"shutdown: {} still running after {} ms, task '{}': {}",
                                     survivor.name, bound.count(), survivor.task, stack));
  }
  RunPhase(Phase::kStopSessions, L"stop sessions");
  RunReleaseWork();
  RunPhase(Phase::kRelease, L"release");
  StopAbandonable();
  static_cast<void>(StopUntilRelease());  // Bounded: the log writer drains what it can.
  native::TerminateThisProcess(kShutdownIncompleteExitCode);
}

void Workers::StopAbandonable() {
  abandon_stop_.request_stop();
  const std::vector<detail::Survivor> survivors = registry_->JoinUntil(
      std::min(deadline_, std::chrono::steady_clock::now() + config_.release_bound),
      detail::JoinGroup::kAbandonable);
  for (const detail::Survivor& survivor : survivors) {
    Log(LogLevel::kInfo,
        std::format(L"shutdown: {} still running after step 5, task '{}'; left to end with the "
                    L"process",
                    survivor.name, survivor.task));
  }
  // From here a left thread's lines are dropped: the program's LogSink can be destroyed.
  forward_log_->Detach();
}

bool Workers::StopUntilRelease() {
  release_stop_.request_stop();
  const std::vector<detail::Survivor> survivors = registry_->JoinUntil(
      std::chrono::steady_clock::now() + config_.release_bound, detail::JoinGroup::kUntilRelease);
  for (const detail::Survivor& survivor : survivors) {
    Log(LogLevel::kWarn, std::format(L"shutdown: {} still running {} ms after step 5, task '{}'",
                                     survivor.name, config_.release_bound.count(), survivor.task));
  }
  return survivors.empty();
}

void Workers::Shutdown(Trigger trigger) {
  // Before any wait: a Workers thread waiting here would hold up the join it waits for.
  if (registry_->IsRegistered(native::CurrentThreadId())) {
    throw std::logic_error("Workers::Shutdown called on a Workers thread");
  }
  std::chrono::milliseconds bound = config_.join_bound;
  {
    std::unique_lock lock(mutex_);
    if (shutdown_ != ShutdownState::kNotStarted) {
      if (shutdown_thread_ != std::this_thread::get_id()) {
        shutdown_done_.wait(lock, [this] { return shutdown_ == ShutdownState::kDone; });
      }
      return;
    }
    shutdown_ = ShutdownState::kRunning;
    shutdown_thread_ = std::this_thread::get_id();
    // A terminable call blocked at the bound is ended by its caller at its own deadline.
    for (const std::unique_ptr<TerminableWorker>& terminable : terminables_) {
      bound = std::max(bound, config_.join_bound + terminable->deadline());
    }
    if (SystemCanEndProcess(trigger)) {
      bound = std::min(bound, config_.system_end_join_bound);
    }
    if (!release_work_.empty()) {
      release_least_ = std::min(config_.release_work_least, bound);
    }
  }
  // Later callers wait for kDone, so it is set on every exit, an exception included.
  const auto done = wil::scope_exit([this] {
    {
      const std::scoped_lock lock(mutex_);
      shutdown_ = ShutdownState::kDone;
    }
    shutdown_done_.notify_all();
  });
  deadline_ = std::chrono::steady_clock::now() + bound;
  Log(LogLevel::kInfo, std::format(L"shutdown: {}", TriggerName(trigger)));

  registry_->Close();
  timer_->Stop();
  RunPhase(Phase::kStopNew, L"stop new operations");

  registry_->RequestStop();
  RunPhase(Phase::kCancel, L"cancel");

  Log(LogLevel::kDebug, L"shutdown step 3: join");
  ReportSurvivors(bound - release_least_);

  RunPhase(Phase::kStopSessions, L"stop sessions");
  RunReleaseWork();
  RunPhase(Phase::kRelease, L"release");
  StopAbandonable();
  if (!StopUntilRelease()) {
    native::TerminateThisProcess(kShutdownIncompleteExitCode);
  }
}

std::wstring_view TriggerName(Trigger trigger) noexcept {
  switch (trigger) {
    case Trigger::kWindowClose:
      return L"window close";
    case Trigger::kFileExit:
      return L"File > Exit";
    case Trigger::kCtrlC:
      return L"Ctrl+C";
    case Trigger::kCtrlBreak:
      return L"Ctrl+Break";
    case Trigger::kConsoleClose:
      return L"console close";
    case Trigger::kLogoff:
      return L"logoff";
    case Trigger::kSystemShutdown:
      return L"system shutdown";
    case Trigger::kEndSession:
      return L"end of session";
    case Trigger::kRunEnd:
      return L"end of run";
    case Trigger::kFatalError:
      return L"fatal error";
  }
  return L"unknown";
}

Trigger TriggerFor(native::ConsoleEvent event) noexcept {
  switch (event) {
    case native::ConsoleEvent::kCtrlC:
      return Trigger::kCtrlC;
    case native::ConsoleEvent::kCtrlBreak:
      return Trigger::kCtrlBreak;
    case native::ConsoleEvent::kClose:
      return Trigger::kConsoleClose;
    case native::ConsoleEvent::kLogoff:
      return Trigger::kLogoff;
    case native::ConsoleEvent::kShutdown:
      return Trigger::kSystemShutdown;
  }
  return Trigger::kFatalError;
}

}  // namespace qi::workers
