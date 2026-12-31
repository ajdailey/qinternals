#include "qi/workers/terminable.h"

#include <wil/resource.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "qi/common/exception_text.h"
#include "task_wrapper.h"
#include "thread_registry.h"

namespace qi::workers {
namespace {

[[nodiscard]] native::KernelEvent CreateEvent() {
  Result<native::KernelEvent> event = native::KernelEvent::Create();
  if (!event) {
    throw std::system_error(static_cast<int>(event.error().code()), std::system_category(),
                            "CreateEventW");
  }
  return std::move(*event);
}

// Holds `written` until the process ends: a thread left in the kernel can still write to it.
void KeepForGood(std::shared_ptr<const void> written) noexcept {
  struct Kept {
    std::mutex mutex;
    std::vector<std::shared_ptr<const void>> all;
  };
  try {
    static Kept& kept = *std::make_unique<Kept>().release();  // Never destroyed.
    const std::scoped_lock lock(kept.mutex);
    kept.all.push_back(std::move(written));
  } catch (...) {
    return;  // Out of memory: freed.
  }
}

}  // namespace

bool InCall::Enter() noexcept {
  CallState expected = CallState::kQueued;
  if (!state_->compare_exchange_strong(expected, CallState::kInCall)) {
    reused_ = true;
    return false;
  }
  entered_->Set();
  return true;
}

void InCall::Leave() noexcept {
  CallState expected = CallState::kInCall;
  if (!state_->compare_exchange_strong(expected, CallState::kLeft)) {
    native::ParkCurrentThread();
  }
}

Result<void> Steps::Run(const std::function<void()>& call) const {
  constexpr std::uint32_t kErrorCancelled = 1223;  // ERROR_CANCELLED
  constexpr std::uint32_t kErrorTimeout = 1460;    // ERROR_TIMEOUT
  if (stopped_->load() || shutdown_->stop_requested()) {
    return std::unexpected(Error::Win32(kErrorCancelled, L"read of another process: canceled"));
  }
  if (spent_ >= most_) {
    return std::unexpected(
        Error::Win32(kErrorTimeout,
                     std::format(L"read of another process: stopped after {} ms", most_.count())));
  }
  const auto begin = std::chrono::steady_clock::now();
  const std::uint64_t at = (step_->load() & ~(kNextStep - 1)) + kNextStep + kInStep;
  step_->store(at);
  call();
  std::uint64_t expected = at;
  if (!step_->compare_exchange_strong(expected, at - kInStep)) {
    native::ParkCurrentThread();  // Given up: the thread is about to be ended.
  }
  spent_ += std::chrono::steady_clock::now() - begin;
  return {};
}

TerminableWorker::TerminableWorker(detail::ThreadRegistry& registry, std::wstring name,
                                   std::chrono::milliseconds deadline, LogSink& log,
                                   std::size_t most_running_on)
    : registry_(&registry),
      name_(std::move(name)),
      deadline_(deadline),
      log_(&log),
      most_running_on_(most_running_on),
      entered_(CreateEvent()),
      done_(CreateEvent()) {
  const std::scoped_lock lock(mutex_);
  static_cast<void>(StartThread());
}

TerminableWorker::~TerminableWorker() {
  for (RunningOn& one : running_on_) {
    if (!native::ThreadHasExited(one.thread.get())) {
      KeepForGood(std::move(one.written));
    }
  }
}

bool TerminableWorker::StartThread() {
  thread_ = registry_->Start(
      name_, [this](detail::ThreadEntry& /*self*/, const std::stop_token& stop) { Run(stop); });
  if (thread_ == nullptr) {
    return false;
  }
  ++started_;
  return true;
}

void TerminableWorker::Run(const std::stop_token& stop) {
  for (;;) {
    CallFunction* call = nullptr;
    {
      std::unique_lock lock(mutex_);
      if (!changed_.wait(lock, stop, [this] { return pending_ != nullptr; })) {
        thread_ = nullptr;  // Under the lock, so a Call sees no thread and returns kStopped.
        return;
      }
      call = std::exchange(pending_, nullptr);
    }
    InCall in_call(state_, entered_, stop);
    bool failed = false;
    try {
      (*call)(in_call);
      if (in_call.reused()) {
        failed = true;
        if (log_->Enabled(LogLevel::kError)) {
          log_->Write(LogLevel::kError, detail::kLogComponent,
                      std::format(L"{}: call failed: InCall::Run called twice", name_));
        }
      }
    } catch (...) {
      failed = true;
      if (log_->Enabled(LogLevel::kError)) {
        log_->Write(LogLevel::kError, detail::kLogComponent,
                    std::format(L"{}: call failed: {}", name_, CurrentExceptionText()));
      }
    }
    failed_.store(failed);
    done_.Set();
  }
}

bool TerminableWorker::Ready() {
  std::erase_if(running_on_,
                [](const RunningOn& one) { return native::ThreadHasExited(one.thread.get()); });
  return thread_ != nullptr || (running_on_.size() < most_running_on_ && StartThread());
}

CallOutcome TerminableWorker::Queue(CallFunction call, const std::stop_token& stop,
                                    const std::function<CallOutcome()>& await) {
  {
    std::unique_lock lock(mutex_);
    if (!changed_.wait(lock, stop, [this] { return !busy_; })) {
      return CallOutcome::kStopped;
    }
    if (!Ready()) {
      return running_on_.size() < most_running_on_ ? CallOutcome::kStopped : CallOutcome::kRefused;
    }
    busy_ = true;
    state_.store(CallState::kQueued);
    entered_.Reset();
    done_.Reset();
    steps_stopped_.store(false);
    pending_ = &call;
  }
  changed_.notify_all();
  const auto idle = wil::scope_exit([this] {
    {
      const std::scoped_lock lock(mutex_);
      busy_ = false;
    }
    changed_.notify_all();
  });
  return await();
}

CallOutcome TerminableWorker::Call(CallFunction call,
                                   std::optional<std::chrono::milliseconds> deadline,
                                   std::shared_ptr<const void> written) {
  return Queue(std::move(call), {}, [&] {
    return Await(std::min(deadline.value_or(deadline_), deadline_), std::move(written));
  });
}

CallOutcome TerminableWorker::CallSteps(StepsFunction call, const std::stop_token& stop,
                                        std::chrono::milliseconds most) {
  return Queue([this, &call, most](
                   InCall& in_call) { call(Steps(step_, steps_stopped_, in_call.stop(), most)); },
               stop, [&] { return AwaitSteps(stop); });
}

CallOutcome TerminableWorker::Await(std::chrono::milliseconds deadline,
                                    std::shared_ptr<const void> written) {
  // Before the call enters InCall::Run the thread is never ended: no deadline.
  if (native::KernelEvent::WaitForEither(entered_, done_, std::nullopt) == 1 ||
      done_.WaitFor(deadline)) {
    return Finished();
  }
  CallState expected = CallState::kInCall;
  if (!state_.compare_exchange_strong(expected, CallState::kAbandoned)) {
    // The call left the blocking region just in time.
    static_cast<void>(done_.WaitFor(std::nullopt));
    return Finished();
  }
  Abandon(deadline, std::move(written));
  return CallOutcome::kAbandoned;
}

CallOutcome TerminableWorker::AwaitSteps(const std::stop_token& stop) {
  constexpr int kLooks = 8;  // In a deadline.
  const std::chrono::milliseconds look = std::max(deadline_ / kLooks, std::chrono::milliseconds{1});
  steps_stopped_.store(stop.stop_requested());
  std::uint64_t seen = step_.load();
  // `seen` can be the step an earlier call was abandoned in: this call's thread is in none yet.
  auto since = std::chrono::steady_clock::now();
  while (!done_.WaitFor(look)) {
    if (stop.stop_requested()) {
      steps_stopped_.store(true);
    }
    const auto now = std::chrono::steady_clock::now();
    if (const std::uint64_t step = step_.load(); step != seen) {
      seen = step;
      since = now;
    }
    if (std::uint64_t expected = seen;
        (seen & (Steps::kInStep | Steps::kAbandoned)) == Steps::kInStep &&
        now - since >= deadline_ &&
        step_.compare_exchange_strong(expected, seen | Steps::kAbandoned)) {
      Abandon(deadline_, nullptr);  // The steps write to what the ended thread holds.
      return CallOutcome::kAbandoned;
    }
  }
  return Finished();
}

void TerminableWorker::Abandon(std::chrono::milliseconds deadline,
                               std::shared_ptr<const void> written) {
  // The thread is inside the blocking call or parked behind it, holding no lock.
  detail::ThreadEntry* ended = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    ended = std::exchange(thread_, nullptr);
  }
  Result<std::optional<native::OwnedThreadHandle>> terminated = registry_->Terminate(ended);
  const bool running_on = terminated && *terminated;
  const std::uint64_t count = ++abandoned_;
  std::wstring_view next = L"thread replaced";
  {
    const std::scoped_lock lock(mutex_);
    if (running_on) {
      running_on_.push_back({.thread = *std::move(*terminated), .written = std::move(written)});
    }
    if (!Ready()) {
      next = running_on_.size() < most_running_on_
                 ? L"no replacement, shutting down"
                 : L"no replacement, too many of these threads still run";
    }
  }
  if (!terminated && log_->Enabled(LogLevel::kError)) {
    log_->Write(LogLevel::kError, detail::kLogComponent,
                std::format(L"{}: {}", name_, terminated.error().ToString()));
  }
  if (log_->Enabled(LogLevel::kInfo)) {
    log_->Write(
        LogLevel::kInfo, detail::kLogComponent,
        std::format(L"{}: call abandoned after {} ms in its blocking call ({} abandoned); "
                    L"{}{}",
                    name_, deadline.count(), count,
                    running_on ? L"its thread ends when the system call does; " : L"", next));
  }
}

}  // namespace qi::workers
